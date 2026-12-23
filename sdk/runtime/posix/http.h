// Linux and Android: one HTTP request; with a form it is a POST of application/x-www-form-urlencoded, else a GET
#pragma once
#include <string>

// the status (0: no answer); a body over max is no answer
long HttpRequest(const std::string& url, const std::string* form, std::string* body, size_t max);
