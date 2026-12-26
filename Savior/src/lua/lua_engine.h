#pragma once
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
namespace lua_scripts {
enum class Output { Move, Wheel, Mouse, Key, Absolute, AbsoluteVirtual };
struct Host {
    std::function<bool(Output,int,int)> output;
    std::function<bool(bool,int)> pressed; // Keyboard HID usage, or Logitech mouse number.
    std::function<bool(int)> keyLock;
    std::function<std::pair<int,int>()> position; // Logitech 0..65535, {-1,-1} when unavailable.
    std::function<bool(const std::string&,bool)> macro;
};
struct Status { bool running=false;std::string message="Lua 已停止";std::vector<std::string> log; };
class Engine {
public:
    Engine();~Engine();
    Engine(const Engine&)=delete;Engine& operator=(const Engine&)=delete;
    void start(std::string source,Host host);
    void stop();
    void mouseEvent(int button,bool down);
    void event(std::string name,int arg=0,std::string family="keyboard");
    Status status()const;
    bool active()const;
    static std::string check(const std::string& source); // Empty means valid Lua 5.1 syntax.
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
