// one HTTP request: Linux through the system's libcurl, loaded when it is first needed (without it: no answer),
// Android through MainActivity.request
#include "posix/http.h"

#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <jni.h>

#include <algorithm>
#include <cstdint>

long HttpRequest(const std::string& url, const std::string* form, std::string* body, size_t max) {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity || env->PushLocalFrame(16) != 0) return 0;
    jbyteArray data = nullptr;
    if (form) {
        data = env->NewByteArray(jsize(form->size()));
        env->SetByteArrayRegion(data, 0, jsize(form->size()), reinterpret_cast<const jbyte*>(form->data()));
    }
    jclass cls = env->GetObjectClass(activity);
    jmethodID m = env->GetStaticMethodID(cls, "request", "(Ljava/lang/String;[BI)[B");
    auto r = static_cast<jbyteArray>(env->CallStaticObjectMethod(cls, m, env->NewStringUTF(url.c_str()), data,
                                                                 jint(std::min<size_t>(max, 1u << 30))));
    long status = 0;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    } else if (jsize n = r ? env->GetArrayLength(r) : 0; n >= 4) {
        uint8_t h[4];
        env->GetByteArrayRegion(r, 0, 4, reinterpret_cast<jbyte*>(h));
        status = long(uint32_t(h[0]) << 24 | uint32_t(h[1]) << 16 | uint32_t(h[2]) << 8 | h[3]);
        if (body) {
            body->resize(size_t(n - 4));
            env->GetByteArrayRegion(r, 4, n - 4, reinterpret_cast<jbyte*>(body->data()));
        }
    }
    env->PopLocalFrame(nullptr);
    return status;
}
#else
#include <curl/curl.h>
#include <dlfcn.h>

#include "core/log.h"

namespace {

struct Curl {
    decltype(&curl_global_init) global_init;
    decltype(&curl_easy_init) init;
    decltype(&curl_easy_setopt) setopt;
    decltype(&curl_easy_perform) perform;
    decltype(&curl_easy_getinfo) getinfo;
    decltype(&curl_easy_cleanup) cleanup;
};

const Curl* Library() {
    static const Curl* lib = []() -> const Curl* {
        void* so = nullptr;
        for (const char* name : {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so"})
            if ((so = dlopen(name, RTLD_NOW | RTLD_LOCAL))) break;
        static Curl c;
        auto get = [&](auto& f, const char* name) {
            f = so ? reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(so, name)) : nullptr;
            return f != nullptr;
        };
        if (!get(c.global_init, "curl_global_init") || !get(c.init, "curl_easy_init") || !get(c.setopt, "curl_easy_setopt") ||
            !get(c.perform, "curl_easy_perform") || !get(c.getinfo, "curl_easy_getinfo") || !get(c.cleanup, "curl_easy_cleanup")) {
            LOGR("http: libcurl was not found: nothing is fetched or sent");
            return nullptr;
        }
        c.global_init(CURL_GLOBAL_DEFAULT);
        return &c;
    }();
    return lib;
}

struct Sink {
    std::string* out;
    size_t max;
};
size_t Take(char* p, size_t size, size_t n, void* user) {
    auto* s = static_cast<Sink*>(user);
    n *= size;
    if (!s->out) return n;
    if (s->out->size() + n > s->max) return 0;
    s->out->append(p, n);
    return n;
}

}  // namespace

long HttpRequest(const std::string& url, const std::string* form, std::string* body, size_t max) {
    const Curl* c = Library();
    CURL* h = c ? c->init() : nullptr;
    if (!h) return 0;
    Sink sink{body, max};
    c->setopt(h, CURLOPT_URL, url.c_str());
    c->setopt(h, CURLOPT_USERAGENT, "HunterRedeemer");
    c->setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    c->setopt(h, CURLOPT_NOSIGNAL, 1L);
    c->setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
    c->setopt(h, CURLOPT_TIMEOUT, 60L);
    c->setopt(h, CURLOPT_WRITEFUNCTION, &Take);
    c->setopt(h, CURLOPT_WRITEDATA, &sink);
    if (form) {
        c->setopt(h, CURLOPT_POSTFIELDSIZE, long(form->size()));
        c->setopt(h, CURLOPT_POSTFIELDS, form->c_str());
    }
    long status = 0;
    if (c->perform(h) == CURLE_OK) c->getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    c->cleanup(h);
    return status;
}
#endif
