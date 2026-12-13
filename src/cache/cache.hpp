#pragma once
#include <filesystem>
#include <string>

class Cache {
    std::filesystem::path current;
    int lock = -1;
    void prune() const;

  public:
    const std::filesystem::path root;
    std::filesystem::path tmp;
    Cache(const std::filesystem::path &root, const std::string &key);
    Cache(const Cache &) = delete;
    ~Cache();
    bool begin(const std::string &mode);
    std::string document(const std::string &url) const;
    void publish(const std::filesystem::path &dest) const;
};

void writefile(const std::filesystem::path &path, std::string_view data);
std::string readfile(std::filesystem::path path);
