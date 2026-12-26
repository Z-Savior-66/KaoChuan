#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include <onnxruntime_cxx_api.h>

#include "model_inspector.h"
#include "include/other_tools.h"
#include "model_crypto/model_crypto.h"
#include "license/LicenseGate.h"

namespace detector
{

namespace
{

std::string trim(std::string s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.pop_back();
    return s;
}

std::string read_quoted(const std::string& blob, size_t& i)
{
    std::string acc;
    const size_t n = blob.size();
    if (i >= n) return acc;
    const char quote = blob[i++];
    while (i < n)
    {
        const char ch = blob[i];
        if (ch == '\\' && i + 1 < n)
        {
            acc.push_back(blob[i + 1]);
            i += 2;
            continue;
        }
        if (ch == quote)
        {
            ++i;
            break;
        }
        acc.push_back(ch);
        ++i;
    }
    return acc;
}

std::vector<std::string> extract_quoted_strings(const std::string& blob)
{
    std::vector<std::string> out;
    const size_t n = blob.size();
    size_t i = 0;
    while (i < n)
    {
        const char c = blob[i];
        if (c == '"' || c == '\'')
            out.push_back(read_quoted(blob, i));
        else
            ++i;
    }
    return out;
}

std::vector<std::string> extract_dict_values(const std::string& blob)
{
    std::vector<std::string> out;
    const size_t n = blob.size();
    size_t i = 0;

    while (i < n && std::isspace(static_cast<unsigned char>(blob[i])))
        ++i;
    if (i < n && blob[i] == '{')
        ++i;

    while (i < n)
    {
        while (i < n && (std::isspace(static_cast<unsigned char>(blob[i])) || blob[i] == ','))
            ++i;
        if (i >= n || blob[i] == '}') break;

        if (blob[i] == '"' || blob[i] == '\'')
            (void)read_quoted(blob, i);
        else
            while (i < n && blob[i] != ':' && blob[i] != ',' && blob[i] != '}'
                   && !std::isspace(static_cast<unsigned char>(blob[i])))
                ++i;

        while (i < n && (std::isspace(static_cast<unsigned char>(blob[i])) || blob[i] == ':'))
            ++i;
        if (i >= n || blob[i] == '}') break;

        if (blob[i] == '"' || blob[i] == '\'')
        {
            out.push_back(read_quoted(blob, i));
        }
        else
        {
            int depth = 0;
            while (i < n && (depth > 0 || (blob[i] != ',' && blob[i] != '}')))
            {
                const char c = blob[i];
                if (c == '{' || c == '[') ++depth;
                else if (c == '}' || c == ']') --depth;
                ++i;
            }
        }
    }
    return out;
}

std::vector<std::string> parse_names_blob(const std::string& blob)
{
    size_t i = 0;
    while (i < blob.size() && std::isspace(static_cast<unsigned char>(blob[i])))
        ++i;
    if (i < blob.size() && blob[i] == '{')
        return extract_dict_values(blob.substr(i));
    return extract_quoted_strings(blob);
}

}

std::vector<std::string> parse_python_dict_names(const std::string& blob)
{
    return parse_names_blob(blob);
}

std::vector<std::string> parse_json_names(const std::string& blob)
{
    const std::string key = "\"names\"";
    const size_t at = blob.find(key);
    if (at == std::string::npos)
        return parse_names_blob(blob);

    size_t i = at + key.size();
    while (i < blob.size() && (std::isspace(static_cast<unsigned char>(blob[i])) || blob[i] == ':'))
        ++i;
    if (i >= blob.size())
        return {};

    const char open = blob[i];
    if (open != '{' && open != '[')
        return parse_names_blob(blob.substr(i));

    const char close = (open == '{') ? '}' : ']';
    int depth = 0;
    size_t j = i;
    for (; j < blob.size(); ++j)
    {
        if (blob[j] == open)
            ++depth;
        else if (blob[j] == close)
        {
            --depth;
            if (depth == 0)
            {
                ++j;
                break;
            }
        }
    }

    const std::string inner = blob.substr(i, j - i);
    if (open == '{')
        return extract_dict_values(inner);
    return extract_quoted_strings(inner);
}

std::string read_ultralytics_engine_header(const std::string& engine_path)
{
    std::ifstream f(std::filesystem::u8path(engine_path), std::ios::binary);
    if (!f)
        return {};
    unsigned char len_bytes[4]{};
    f.read(reinterpret_cast<char*>(len_bytes), 4);
    if (!f)
        return {};
    const uint32_t meta_len =
        static_cast<uint32_t>(len_bytes[0]) |
        (static_cast<uint32_t>(len_bytes[1]) << 8) |
        (static_cast<uint32_t>(len_bytes[2]) << 16) |
        (static_cast<uint32_t>(len_bytes[3]) << 24);
    if (meta_len == 0 || meta_len > 64 * 1024)
        return {};
    std::string blob(meta_len, '\0');
    f.read(blob.data(), static_cast<std::streamsize>(meta_len));
    if (!f || blob.empty() || (blob.front() != '{' && blob.front() != '['))
        return {};
    return blob;
}

std::vector<std::string> read_sidecar_class_names(const std::string& model_path,
                                                  ClassNamesSource* source_out)
{
    std::error_code ec;
    std::filesystem::path path(std::filesystem::u8path(model_path));
    const std::filesystem::path stem = path.parent_path() / path.stem();
    const std::filesystem::path json_path = std::filesystem::u8path(stem.u8string() + ".json");
    const std::filesystem::path names_path = std::filesystem::u8path(stem.u8string() + ".names");

    if (std::filesystem::exists(json_path, ec))
    {
        std::ifstream f(json_path);
        if (f)
        {
            std::stringstream ss;
            ss << f.rdbuf();
            auto names = parse_json_names(ss.str());
            if (!names.empty())
            {
                if (source_out) *source_out = ClassNamesSource::SidecarJson;
                return names;
            }
        }
    }

    if (std::filesystem::exists(names_path, ec))
    {
        std::ifstream f(names_path);
        if (f)
        {
            std::vector<std::string> names;
            std::string line;
            while (std::getline(f, line))
            {
                auto trimmed = trim(line);
                if (!trimmed.empty())
                    names.push_back(trimmed);
            }
            if (!names.empty())
            {
                if (source_out) *source_out = ClassNamesSource::SidecarNames;
                return names;
            }
        }
    }

    return {};
}

void pad_class_names(ModelMetadata& md, int expected_count)
{
    if (expected_count < 0)
        expected_count = 0;

    if (expected_count == 0 && !md.class_names.empty())
        expected_count = static_cast<int>(md.class_names.size());

    md.class_count = (std::max)(md.class_count, expected_count);

    if (md.class_count < 0)
        md.class_count = expected_count;

    while (static_cast<int>(md.class_names.size()) < md.class_count)
    {
        md.class_names.push_back("class_" + std::to_string(md.class_names.size()));
    }
    if (static_cast<int>(md.class_names.size()) > md.class_count)
        md.class_names.resize(static_cast<size_t>(md.class_count));

    if (md.class_names.empty() && md.source == ClassNamesSource::None)
        md.source = ClassNamesSource::Fallback;
}

ModelMetadata inspect_onnx_model(const std::string& model_path, bool verbose)
{
    ModelMetadata out;

    try
    {
        Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "ModelInspector");
        Ort::SessionOptions options;
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        options.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);

        Ort::Session session(nullptr);
        oliver::Payload payload;
        if (std::filesystem::u8path(model_path).extension() == ".apom")
        {
            std::string innerExt = std::filesystem::u8path(model_path).stem().extension().u8string();
            std::transform(innerExt.begin(), innerExt.end(), innerExt.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (innerExt != ".onnx" ||
                !license::DecryptModel(model_path, &payload.bytes)) return out;
            session = Ort::Session(env, payload.bytes.data(), payload.bytes.size(), options);
        }
        else if (oliver::is_oliver_path(model_path))
        {
            std::string error;
            if (!oliver::decrypt_file(model_path, payload, error))
            {
                if (verbose)
                    std::cerr << "[ModelInspector] oliver 模型解密失败: " << error << std::endl;
                return out;
            }
            if (payload.type != oliver::PayloadType::Onnx)
            {
                if (verbose)
                    std::cerr << "[ModelInspector] oliver 文件不是 ONNX 模型。" << std::endl;
                return out;
            }
            session = Ort::Session(env, payload.bytes.data(), payload.bytes.size(), options);
        }
        else
        {
            std::wstring wide_path = Utf8ToWide(model_path);
            session = Ort::Session(env, wide_path.c_str(), options);
        }

        Ort::TypeInfo input_type_info = session.GetInputTypeInfo(0);
        auto input_tensor_info = input_type_info.GetTensorTypeAndShapeInfo();
        std::vector<int64_t> input_shape = input_tensor_info.GetShape();

        out.fixed_input_size = true;
        out.fixed_input_size_known = true;
        for (int64_t dim : input_shape)
        {
            if (dim <= 0)
            {
                out.fixed_input_size = false;
                break;
            }
        }

        if (input_shape.size() == 4)
        {
            const int64_t h = input_shape[2];
            const int64_t w = input_shape[3];
            const int64_t max_int = static_cast<int64_t>((std::numeric_limits<int>::max)());
            if (h > 0 && w > 0 && h <= max_int && w <= max_int)
            {
                out.input_width  = static_cast<int>(w);
                out.input_height = static_cast<int>(h);
            }
        }

        Ort::TypeInfo output_type_info = session.GetOutputTypeInfo(0);
        auto output_tensor_info = output_type_info.GetTensorTypeAndShapeInfo();
        std::vector<int64_t> output_shape = output_tensor_info.GetShape();
        out.output_shape = output_shape;
        if (output_shape.size() == 3)
        {
            const int64_t dim1 = output_shape[1];
            const int64_t dim2 = output_shape[2];
            const int64_t max_int = static_cast<int64_t>((std::numeric_limits<int>::max)());

            if (dim1 > 4 && dim1 <= max_int && (dim2 <= 0 || dim1 <= dim2))
            {
                out.class_count = static_cast<int>(dim1) - 4;
            }
            else if (dim2 > 4 && dim2 <= max_int)
            {
                out.class_count = static_cast<int>(dim2) - 4;
            }
        }

        try
        {
            Ort::ModelMetadata metadata = session.GetModelMetadata();
            Ort::AllocatorWithDefaultOptions allocator;
            auto val = metadata.LookupCustomMetadataMapAllocated("names", allocator);
            if (val)
            {
                std::string blob = val.get();
                out.class_names = parse_python_dict_names(blob);
                if (out.class_names.empty())
                    out.class_names = parse_json_names(blob);
                if (!out.class_names.empty())
                    out.source = ClassNamesSource::OnnxCustomMetadata;
            }
        }
        catch (const std::exception& e)
        {
            if (verbose)
                std::cerr << "[ModelInspector] Reading ONNX metadata failed: " << e.what() << std::endl;
        }

        if (!out.class_names.empty()
            && static_cast<int>(out.class_names.size()) > out.class_count)
        {
            out.class_count = static_cast<int>(out.class_names.size());
        }
    }
    catch (const std::exception& e)
    {
        if (verbose)
            std::cerr << "[ModelInspector] ONNX inspection failed: " << e.what() << std::endl;
    }

    if (out.class_names.empty())
    {
        ClassNamesSource source = ClassNamesSource::None;
        auto sidecar = read_sidecar_class_names(model_path, &source);
        if (!sidecar.empty())
        {
            out.class_names = std::move(sidecar);
            out.source = source;
        }
    }

    pad_class_names(out, out.class_count);
    return out;
}

}
