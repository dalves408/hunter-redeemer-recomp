// Linux and Android: one HTTP request; with a form it is a POST of application/x-www-form-urlencoded, else a GET
#pragma once
#include <cstdint>
#include <functional>
#include <string>

// the status (0: no answer); a body over max is no answer
long HttpRequest(const std::string& url, const std::string* form, std::string* body, size_t max);

#ifndef __ANDROID__
// a large file, going on from what path already holds; at gets the bytes there are and stops it with false
long HttpDownload(const std::string& url, const std::string& path, const std::function<bool(uint64_t)>& at);
#endif
