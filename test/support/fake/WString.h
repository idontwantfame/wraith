// Host stand-in for Arduino's String and IPAddress: just what the firmware uses.
#pragma once

#include <cctype>
#include <cstdint>
#include <string>

class String : public std::string {
 public:
  using std::string::string;
  String() = default;
  String(const std::string& s) : std::string(s) {}
  int indexOf(char c, int from = 0) const {
    const size_t at = find(c, from);
    return at == npos ? -1 : static_cast<int>(at);
  }
  String substring(int from, int to) const { return String(substr(from, to - from)); }
  void toLowerCase() {
    for (char& c : *this) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  void trim() {
    const size_t from = find_first_not_of(" \t\r\n");
    const size_t to = find_last_not_of(" \t\r\n");
    *this = from == npos ? String() : String(substr(from, to - from + 1));
  }
  bool startsWith(const char* prefix) const { return rfind(prefix, 0) == 0; }
};
inline String operator+(const String& a, const char* b) { return String(std::string(a) + b); }
inline String operator+(const char* a, const String& b) { return String(a + std::string(b)); }

class IPAddress {
 public:
  IPAddress() = default;
  IPAddress(int a, int b, int c, int d)
      : text_(std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c) + "." +
              std::to_string(d)) {}
  String toString() const { return String(text_); }
  bool operator==(const IPAddress& o) const { return text_ == o.text_; }
  bool operator!=(const IPAddress& o) const { return text_ != o.text_; }

 private:
  std::string text_ = "0.0.0.0";
};
