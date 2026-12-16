#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <curl/curl.h>

/* Test-kit only. Never linked into or shipped with the client package. */
CURLMcode curl_multi_add_handle(CURLM *multi, CURL *easy)
{
    CURLMcode (*add)(CURLM *, CURL *) = dlsym(RTLD_NEXT, "curl_multi_add_handle");
    const char *cert = getenv("AMF_TEST_FIXTURE_CA");
    if(!add)
        return CURLM_INTERNAL_ERROR;
    if(cert && *cert && curl_easy_setopt(easy, CURLOPT_CAINFO, cert) != CURLE_OK)
        return CURLM_INTERNAL_ERROR;
    return add(multi, easy);
}
