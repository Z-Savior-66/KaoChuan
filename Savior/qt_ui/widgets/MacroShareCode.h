#pragma once
#include "MacroTextCodec.h"
#include <QCryptographicHash>
namespace macro_share {
inline QString encode(const std::vector<macros::Program>& programs){
    const auto json=macro_text::encode(programs).toUtf8();
    const auto payload=json.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals);
    const auto digest=QCryptographicHash::hash(json,QCryptographicHash::Sha256).toHex().left(24);
    return QString::fromLatin1("APM1."+payload+"."+digest);
}
inline bool decode(QString code,std::vector<macros::Program>& output,QString& error){
    code=code.trimmed();
    if(code.size()>3*1024*1024){error=QStringLiteral("分享码超过大小限制");return false;}
    const auto parts=code.split('.');
    if(parts.size()!=3||parts[0]!="APM1"){error=QStringLiteral("分享码格式不正确，需要 APM1 开头");return false;}
    const auto decoded=QByteArray::fromBase64Encoding(parts[1].toLatin1(),QByteArray::Base64UrlEncoding|QByteArray::AbortOnBase64DecodingErrors);
    if(!decoded||decoded.decoded.size()>2*1024*1024||QCryptographicHash::hash(decoded.decoded,QCryptographicHash::Sha256).toHex().left(24)!=parts[2].toLatin1()){
        error=QStringLiteral("分享码不完整或校验失败，请重新复制");return false;
    }
    return macro_text::decode(QString::fromUtf8(decoded.decoded),output,error);
}
}
