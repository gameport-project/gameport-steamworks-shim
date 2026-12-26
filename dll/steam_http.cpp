/* Copyright (C) 2019 Mr Goldberg
   This file is part of the Goldberg Emulator

   The Goldberg Emulator is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 3 of the License, or (at your option) any later version.

   The Goldberg Emulator is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the Goldberg Emulator; if not, see
   <http://www.gnu.org/licenses/>.  */

#include "steam_http.h"
#include "gameport_workshop.h"
#include <strings.h>

Steam_HTTP::Steam_HTTP(class Settings *settings, class Networking *network, class SteamCallResults *callback_results, class SteamCallBacks *callbacks, class RunEveryRunCB *run_every_runcb)
{
    this->settings = settings;
    this->network = network;
    this->callback_results = callback_results;
    this->callbacks = callbacks;
    this->run_every_runcb = run_every_runcb;
    this->run_every_runcb->add(&Steam_HTTP::run, this);
}

Steam_HTTP::~Steam_HTTP()
{
    run_every_runcb->remove(&Steam_HTTP::run, this);
    for (auto &request : requests) {
        if (!request.call.empty()) gp_hook::calls().cancel(request.call);
    }
}

void Steam_HTTP::run(void *object)
{
    ((Steam_HTTP *)object)->look();
}

// The parameters of a request go in its address, or in its content for the methods that have one.
static bool params_in_content(EHTTPMethod method)
{
    return method == k_EHTTPMethodPOST || method == k_EHTTPMethodPUT || method == k_EHTTPMethodPATCH;
}

static const char *method_name(EHTTPMethod method)
{
    switch (method) {
        case k_EHTTPMethodGET: return "GET";
        case k_EHTTPMethodHEAD: return "HEAD";
        case k_EHTTPMethodPOST: return "POST";
        case k_EHTTPMethodPUT: return "PUT";
        case k_EHTTPMethodDELETE: return "DELETE";
        case k_EHTTPMethodOPTIONS: return "OPTIONS";
        case k_EHTTPMethodPATCH: return "PATCH";
        default: return NULL;
    }
}

static std::string url_encoded(const std::vector<std::pair<std::string, std::string>> &params)
{
    static const char digits[] = "0123456789ABCDEF";
    auto encoded = [](const std::string &text) {
        std::string out;
        for (unsigned char c : text) {
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.' || c == '~') {
                out += (char)c;
            } else {
                out += '%'; out += digits[c >> 4]; out += digits[c & 15];
            }
        }
        return out;
    };

    std::string out;
    for (auto &param : params) {
        if (!out.empty()) out += '&';
        out += encoded(param.first) + "=" + encoded(param.second);
    }
    return out;
}

// The site of an address, all that is written in the log: the rest can hold a key.
static std::string site_of(const std::string &url)
{
    size_t start = url.find("://");
    start = start == std::string::npos ? 0 : start + 3;
    std::string site = url.substr(start, url.find_first_of("/?#", start) - start);
    const size_t at = site.rfind('@');
    return at == std::string::npos ? site : site.substr(at + 1);
}

static bool same_name(const std::string &a, const char *b)
{
    return strcasecmp(a.c_str(), b) == 0;
}

// A header that came several times is one value, its parts separated by commas.
static bool answer_header(const Steam_Http_Request *request, const char *name, std::string &value)
{
    if (!request || !name) return false;
    bool found = false;
    for (auto &header : request->answer_headers) {
        if (!same_name(header.first, name)) continue;
        if (found) value += ", ";
        value += header.second;
        found = true;
    }
    return found;
}

// The request, when it can still be changed.
Steam_Http_Request *Steam_HTTP::unsent(HTTPRequestHandle hRequest)
{
    Steam_Http_Request *request = get_request(hRequest);
    return request && !request->sent ? request : NULL;
}

// Gives the request to the hook. False when there is no hook, or it cannot be written.
bool Steam_HTTP::ask(Steam_Http_Request &request)
{
    const char *method = method_name(request.method);
    if (!method || !gp_hook::calls().available()) return false;

    std::string url = request.url, body = request.body, type = request.body_type;
    bool has_body = request.has_body;
    if (!request.params.empty()) {
        if (params_in_content(request.method)) {
            body = url_encoded(request.params);
            type = "application/x-www-form-urlencoded";
            has_body = true;
        } else {
            std::string anchor;
            const size_t hash = url.find('#');
            if (hash != std::string::npos) { anchor = url.substr(hash); url.resize(hash); }
            url += (url.find('?') == std::string::npos ? "?" : "&") + url_encoded(request.params) + anchor;
        }
    }

    gp_hook::Fields fields;
    fields.add("method", method);
    fields.add("url", url);
    fields.add("activity", (long long)request.activity_timeout);
    fields.add("total", (long long)request.total_timeout);
    fields.add("agent", "Valve/Steam HTTP Client 1.0 (" + std::to_string(settings->get_local_game_id().AppID()) + ")" + (request.agent.empty() ? "" : " " + request.agent));
    if (has_body && !type.empty()) fields.add("type", type);
    for (auto &header : request.headers) fields.add("header", header.first + "\n" + header.second);
    for (auto &container : containers) {
        if (container.handle != request.cookies) continue;
        fields.add("cookies", (long long)container.handle);
        fields.add("keep", container.keeps_answers ? 1LL : 0LL);
        for (auto &cookie : container.set) fields.add("cookie", cookie);
    }

    request.call = gp_hook::calls().ask("http", fields, has_body ? &body : nullptr);
    return !request.call.empty();
}

bool Steam_HTTP::send(HTTPRequestHandle hRequest, SteamAPICall_t *pCallHandle, bool streaming)
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = unsent(hRequest);
    if (!request) return false;

    if (request->response.empty() && ask(*request)) {
        request->sent = true;
        request->streaming = streaming;
        request->sent_at = std::chrono::high_resolution_clock::now();
        request->api_call = callback_results->reserveKept();
        if (pCallHandle) *pCallHandle = request->api_call;
        return true;
    }

    // Nothing but the local file can answer: at once, and not in pieces.
    if (streaming) return false;
    request->sent = true;
    request->finished = true;
    request->received = request->response.size();
    request->status = request->response.empty() ? 404 : 200;

    struct HTTPRequestCompleted_t data = {};
    data.m_hRequest = request->handle;
    data.m_ulContextValue = request->context_value;
    data.m_bRequestSuccessful = !request->response.empty();
    data.m_eStatusCode = (EHTTPStatusCode)request->status;
    data.m_unBodySize = request->response.size();
    SteamAPICall_t call = callback_results->addCallResult(data.k_iCallback, &data, sizeof(data), 0.1);
    if (pCallHandle) *pCallHandle = call;
    return true;
}

void Steam_HTTP::finish(Steam_Http_Request &request, bool answered)
{
    request.finished = true;
    if (!answered) request.status = 0;

    struct HTTPRequestCompleted_t data = {};
    data.m_hRequest = request.handle;
    data.m_ulContextValue = request.context_value;
    data.m_bRequestSuccessful = answered;
    data.m_eStatusCode = (EHTTPStatusCode)request.status;
    data.m_unBodySize = (uint32)request.received;
    callback_results->finishKept(request.api_call, data.k_iCallback, &data, sizeof(data));
    gameport_trace("web request: %s %s -> %d, %llu bytes%s", method_name(request.method), site_of(request.url).c_str(), request.status, request.received, answered ? "" : request.timed_out ? " (too long)" : " (failed)");
}

// Where the requests that were sent are. Runs with the callbacks of the game.
void Steam_HTTP::look()
{
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    bool waiting = false;
    for (auto &request : requests) waiting = waiting || (request.sent && !request.finished);
    if (!waiting || !check_timedout(looked, 0.015)) return;
    looked = std::chrono::high_resolution_clock::now();
    for (auto &request : requests) {
        if (request.sent && !request.finished) look_at(request);
    }
}

#define HTTP_PIECE (256 * 1024)
#define HTTP_PIECES_AT_ONCE 4
#define HTTP_SILENCE_SECONDS 600.0

void Steam_HTTP::look_at(Steam_Http_Request &request)
{
    gp_hook::Calls &hook = gp_hook::calls();
    if (!request.taken) {
        request.moved_at = std::chrono::high_resolution_clock::now();
        request.taken = hook.taken(request.call);
        // The hook reads a question within a moment. When it does not, it is gone.
        if (!request.taken && check_timedout(request.sent_at, 20.0)) {
            hook.cancel(request.call);
            finish(request, false);
        }
        if (!request.taken) return;
    }

    // Looked at before the content: once it is there, the content is whole.
    gp_hook::Fields done;
    const bool ended = hook.answer(request.call, "done", done);

    if (!request.has_head) {
        gp_hook::Fields head;
        if (hook.answer(request.call, "head", head)) {
            request.has_head = true;
            request.status = (int)head.number("status");
            request.expected = head.number("length", -1);
            for (auto &line : head.every("header")) {
                const size_t cut = line.find('\n');
                if (cut != std::string::npos) request.answer_headers.emplace_back(line.substr(0, cut), line.substr(cut + 1));
            }
            if (request.streaming) {
                struct HTTPRequestHeadersReceived_t data = {};
                data.m_hRequest = request.handle;
                data.m_ulContextValue = request.context_value;
                callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
            }
        }
    }

    const unsigned long long size = hook.content_size(request.call);
    if (ended || size != request.seen) {
        request.seen = size;
        request.moved_at = std::chrono::high_resolution_clock::now();
    } else if (check_timedout(request.moved_at, std::max(HTTP_SILENCE_SECONDS, 2.0 * request.activity_timeout + 60.0))) {
        // The hook keeps the time limits. This is for an answer that will never come: no room to write it, or its files cleared.
        hook.cancel(request.call);
        request.timed_out = true;
        finish(request, false);
        return;
    }
    if (request.streaming && request.has_head) {
        for (int i = 0; i < HTTP_PIECES_AT_ONCE && request.received < size; ++i) {
            struct HTTPRequestDataReceived_t data = {};
            data.m_hRequest = request.handle;
            data.m_ulContextValue = request.context_value;
            data.m_cOffset = (uint32)request.received;
            data.m_cBytesReceived = (uint32)std::min<unsigned long long>(size - request.received, HTTP_PIECE);
            request.received += data.m_cBytesReceived;
            callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
        }
        if (request.received < size) return;
    } else {
        request.received = size;
    }

    if (ended) {
        request.timed_out = done.get("result") == "timeout";
        finish(request, request.has_head && done.get("result") == "ok");
    }
}

Steam_Http_Request *Steam_HTTP::get_request(HTTPRequestHandle hRequest)
{
    auto conn = std::find_if(requests.begin(), requests.end(), [&hRequest](struct Steam_Http_Request const& conn) { return conn.handle == hRequest;});
    if (conn == requests.end()) return NULL;
    return &(*conn);
}

// Initializes a new HTTP request, returning a handle to use in further operations on it.  Requires
// the method (GET or POST) and the absolute URL for the request.  Both http and https are supported,
// so this string must start with http:// or https:// and should look like http://store.steampowered.com/app/250/ 
// or such.
HTTPRequestHandle Steam_HTTP::CreateHTTPRequest( EHTTPMethod eHTTPRequestMethod, const char *pchAbsoluteURL )
{
    PRINT_DEBUG("CreateHTTPRequest %i %s\n", eHTTPRequestMethod, pchAbsoluteURL);
    if (!pchAbsoluteURL) return INVALID_HTTPREQUEST_HANDLE;
    std::string url = pchAbsoluteURL;
    const std::string asked_url = url;
    unsigned url_index = 0;
    if (url.rfind("https://", 0) == 0) {
        url_index = sizeof("https://") - 1;
    } else if (url.rfind("http://", 0) == 0) {
        url_index = sizeof("http://") - 1;
    }

    struct Steam_Http_Request request;
    if (url_index) {
        if (url[url.size() - 1] == '/') url += "index.html";
        std::string file_path = Local_Storage::get_game_settings_path() + "http/" + url.substr(url_index);
        unsigned long long file_size = file_size_(file_path);
        if (file_size) {
            request.response.resize(file_size);
            long long read = Local_Storage::get_file_data(file_path, (char *)request.response.data(), file_size, 0);
            if (read < 0) read = 0;
            if (read != file_size) request.response.resize(read);
        }
    }

    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    static HTTPRequestHandle h;
    ++h;

    request.handle = h;
    request.context_value = 0;
    request.method = eHTTPRequestMethod;
    request.url = asked_url;

    requests.push_back(request);
    return request.handle;
}


// Set a context value for the request, which will be returned in the HTTPRequestCompleted_t callback after
// sending the request.  This is just so the caller can easily keep track of which callbacks go with which request data.
bool Steam_HTTP::SetHTTPRequestContextValue( HTTPRequestHandle hRequest, uint64 ulContextValue )
{
    PRINT_DEBUG("SetHTTPRequestContextValue\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = get_request(hRequest);
    if (!request) return false;

    request->context_value = ulContextValue;
    return true;
}


// Set a timeout in seconds for the HTTP request, must be called prior to sending the request.  Default
// timeout is 60 seconds if you don't call this.  Returns false if the handle is invalid, or the request
// has already been sent.
bool Steam_HTTP::SetHTTPRequestNetworkActivityTimeout( HTTPRequestHandle hRequest, uint32 unTimeoutSeconds )
{
    PRINT_DEBUG("SetHTTPRequestNetworkActivityTimeout\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = unsent(hRequest);
    if (!request) return false;

    request->activity_timeout = unTimeoutSeconds;
    return true;
}


// Set a request header value for the request, must be called prior to sending the request.  Will 
// return false if the handle is invalid or the request is already sent.
bool Steam_HTTP::SetHTTPRequestHeaderValue( HTTPRequestHandle hRequest, const char *pchHeaderName, const char *pchHeaderValue )
{
    PRINT_DEBUG("SetHTTPRequestHeaderValue\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = unsent(hRequest);
    if (!request || !pchHeaderName || !*pchHeaderName || !pchHeaderValue) return false;

    for (auto &header : request->headers) {
        if (same_name(header.first, pchHeaderName)) {
            header.second = pchHeaderValue;
            return true;
        }
    }
    request->headers.emplace_back(pchHeaderName, pchHeaderValue);
    return true;
}


// Set a GET or POST parameter value on the request, which is set will depend on the EHTTPMethod specified
// when creating the request.  Must be called prior to sending the request.  Will return false if the 
// handle is invalid or the request is already sent.
bool Steam_HTTP::SetHTTPRequestGetOrPostParameter( HTTPRequestHandle hRequest, const char *pchParamName, const char *pchParamValue )
{
    PRINT_DEBUG("SetHTTPRequestGetOrPostParameter\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = unsent(hRequest);
    if (!request || !pchParamName || !pchParamValue) return false;
    // The content given whole is the only content.
    if (request->has_body && params_in_content(request->method)) return false;

    request->params.emplace_back(pchParamName, pchParamValue);
    return true;
}


// Sends the HTTP request, will return false on a bad handle, otherwise use SteamCallHandle to wait on
// asynchronous response via callback.
//
// Note: If the user is in offline mode in Steam, then this will add a only-if-cached cache-control 
// header and only do a local cache lookup rather than sending any actual remote request.
bool Steam_HTTP::SendHTTPRequest( HTTPRequestHandle hRequest, SteamAPICall_t *pCallHandle )
{
    PRINT_DEBUG("SendHTTPRequest %u %p\n", hRequest, pCallHandle);
    return send(hRequest, pCallHandle, false);
}


// Sends the HTTP request, will return false on a bad handle, otherwise use SteamCallHandle to wait on
// asynchronous response via callback for completion, and listen for HTTPRequestHeadersReceived_t and 
// HTTPRequestDataReceived_t callbacks while streaming.
bool Steam_HTTP::SendHTTPRequestAndStreamResponse( HTTPRequestHandle hRequest, SteamAPICall_t *pCallHandle )
{
    PRINT_DEBUG("SendHTTPRequestAndStreamResponse\n");
    return send(hRequest, pCallHandle, true);
}


// Defers a request you have sent, the actual HTTP client code may have many requests queued, and this will move
// the specified request to the tail of the queue.  Returns false on invalid handle, or if the request is not yet sent.
bool Steam_HTTP::DeferHTTPRequest( HTTPRequestHandle hRequest )
{
    PRINT_DEBUG("DeferHTTPRequest\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    // Requests do not wait for one another here: there is no order to change.
    Steam_Http_Request *request = get_request(hRequest);
    return request && request->sent;
}


// Prioritizes a request you have sent, the actual HTTP client code may have many requests queued, and this will move
// the specified request to the head of the queue.  Returns false on invalid handle, or if the request is not yet sent.
bool Steam_HTTP::PrioritizeHTTPRequest( HTTPRequestHandle hRequest )
{
    PRINT_DEBUG("PrioritizeHTTPRequest\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    // Requests do not wait for one another here: there is no order to change.
    Steam_Http_Request *request = get_request(hRequest);
    return request && request->sent;
}


// Checks if a response header is present in a HTTP response given a handle from HTTPRequestCompleted_t, also 
// returns the size of the header value if present so the caller and allocate a correctly sized buffer for
// GetHTTPResponseHeaderValue.
bool Steam_HTTP::GetHTTPResponseHeaderSize( HTTPRequestHandle hRequest, const char *pchHeaderName, uint32 *unResponseHeaderSize )
{
    PRINT_DEBUG("GetHTTPResponseHeaderSize\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (unResponseHeaderSize) *unResponseHeaderSize = 0;
    std::string value;
    if (!answer_header(get_request(hRequest), pchHeaderName, value)) return false;

    // With the zero that ends the text.
    if (unResponseHeaderSize) *unResponseHeaderSize = value.size() + 1;
    return true;
}


// Gets header values from a HTTP response given a handle from HTTPRequestCompleted_t, will return false if the
// header is not present or if your buffer is too small to contain it's value.  You should first call 
// BGetHTTPResponseHeaderSize to check for the presence of the header and to find out the size buffer needed.
bool Steam_HTTP::GetHTTPResponseHeaderValue( HTTPRequestHandle hRequest, const char *pchHeaderName, uint8 *pHeaderValueBuffer, uint32 unBufferSize )
{
    PRINT_DEBUG("GetHTTPResponseHeaderValue\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    std::string value;
    if (!answer_header(get_request(hRequest), pchHeaderName, value)) return false;
    if (!pHeaderValueBuffer || unBufferSize < value.size()) return false;

    memcpy(pHeaderValueBuffer, value.data(), value.size());
    if (unBufferSize > value.size()) pHeaderValueBuffer[value.size()] = 0;
    return true;
}


// Gets the size of the body data from a HTTP response given a handle from HTTPRequestCompleted_t, will return false if the 
// handle is invalid.
bool Steam_HTTP::GetHTTPResponseBodySize( HTTPRequestHandle hRequest, uint32 *unBodySize )
{
    PRINT_DEBUG("GetHTTPResponseBodySize\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = get_request(hRequest);
    if (!request) return false;

    if (unBodySize) *unBodySize = request->finished ? (uint32)request->received : 0;
    return true;
}


// Gets the body data from a HTTP response given a handle from HTTPRequestCompleted_t, will return false if the 
// handle is invalid or is to a streaming response, or if the provided buffer is not the correct size.  Use BGetHTTPResponseBodySize first to find out
// the correct buffer size to use.
bool Steam_HTTP::GetHTTPResponseBodyData( HTTPRequestHandle hRequest, uint8 *pBodyDataBuffer, uint32 unBufferSize )
{
    PRINT_DEBUG("GetHTTPResponseBodyData\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = get_request(hRequest);
    if (!request || !request->finished || request->streaming) return false;
    if (unBufferSize < request->received) return false;
    if (!pBodyDataBuffer) return request->received == 0;

    if (request->call.empty()) {
        memcpy(pBodyDataBuffer, request->response.data(), request->response.size());
        return true;
    }
    return gp_hook::calls().content(request->call, 0, pBodyDataBuffer, request->received);
}


// Gets the body data from a streaming HTTP response given a handle from HTTPRequestDataReceived_t. Will return false if the 
// handle is invalid or is to a non-streaming response (meaning it wasn't sent with SendHTTPRequestAndStreamResponse), or if the buffer size and offset 
// do not match the size and offset sent in HTTPRequestDataReceived_t.
bool Steam_HTTP::GetHTTPStreamingResponseBodyData( HTTPRequestHandle hRequest, uint32 cOffset, uint8 *pBodyDataBuffer, uint32 unBufferSize )
{
    PRINT_DEBUG("GetHTTPStreamingResponseBodyData\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = get_request(hRequest);
    if (!request || !request->streaming || !pBodyDataBuffer) return false;
    // Only what the game was told of.
    if ((unsigned long long)cOffset + unBufferSize > request->received) return false;

    return gp_hook::calls().content(request->call, cOffset, pBodyDataBuffer, unBufferSize);
}


// Releases an HTTP response handle, should always be called to free resources after receiving a HTTPRequestCompleted_t
// callback and finishing using the response.
bool Steam_HTTP::ReleaseHTTPRequest( HTTPRequestHandle hRequest )
{
    PRINT_DEBUG("ReleaseHTTPRequest\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    auto c = std::begin(requests);
    while (c != std::end(requests)) {
        if (c->handle == hRequest) {
            if (!c->call.empty()) {
                if (!c->finished) callback_results->dropKept(c->api_call);
                gp_hook::calls().cancel(c->call);
            }
            c = requests.erase(c);
            return true;
        } else {
            ++c;
        }
    }

    return false;
}


// Gets progress on downloading the body for the request.  This will be zero unless a response header has already been
// received which included a content-length field.  For responses that contain no content-length it will report
// zero for the duration of the request as the size is unknown until the connection closes.
bool Steam_HTTP::GetHTTPDownloadProgressPct( HTTPRequestHandle hRequest, float *pflPercentOut )
{
    PRINT_DEBUG("GetHTTPDownloadProgressPct\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = get_request(hRequest);
    if (!request) return false;

    float percent = 0.0f;
    if (request->finished && request->status) percent = 100.0f;
    else if (request->expected > 0) percent = std::min(100.0f, (float)(100.0 * request->received / request->expected));
    if (pflPercentOut) *pflPercentOut = percent;
    return true;
}


// Sets the body for an HTTP Post request.  Will fail and return false on a GET request, and will fail if POST params
// have already been set for the request.  Setting this raw body makes it the only contents for the post, the pchContentType
// parameter will set the content-type header for the request so the server may know how to interpret the body.
bool Steam_HTTP::SetHTTPRequestRawPostBody( HTTPRequestHandle hRequest, const char *pchContentType, uint8 *pubBody, uint32 unBodyLen )
{
    PRINT_DEBUG("SetHTTPRequestRawPostBody\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = unsent(hRequest);
    if (!request || (!pubBody && unBodyLen)) return false;
    if (request->method == k_EHTTPMethodGET || request->method == k_EHTTPMethodHEAD) return false;
    if (!request->params.empty() && params_in_content(request->method)) return false;

    request->has_body = true;
    request->body.assign((const char *)pubBody, unBodyLen);
    request->body_type = pchContentType ? pchContentType : "";
    return true;
}


// Creates a cookie container handle which you must later free with ReleaseCookieContainer().  If bAllowResponsesToModify=true
// than any response to your requests using this cookie container may add new cookies which may be transmitted with
// future requests.  If bAllowResponsesToModify=false than only cookies you explicitly set will be sent.  This API is just for
// during process lifetime, after steam restarts no cookies are persisted and you have no way to access the cookie container across
// repeat executions of your process.
HTTPCookieContainerHandle Steam_HTTP::CreateCookieContainer( bool bAllowResponsesToModify )
{
    PRINT_DEBUG("CreateCookieContainer\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    // One count for the client and the game server: the hook knows a container by its number.
    static HTTPCookieContainerHandle last;
    Steam_Http_Cookies container;
    container.handle = ++last;
    container.keeps_answers = bAllowResponsesToModify;
    containers.push_back(container);
    return container.handle;
}


// Release a cookie container you are finished using, freeing it's memory
bool Steam_HTTP::ReleaseCookieContainer( HTTPCookieContainerHandle hCookieContainer )
{
    PRINT_DEBUG("ReleaseCookieContainer\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    for (auto c = containers.begin(); c != containers.end(); ++c) {
        if (c->handle != hCookieContainer) continue;
        containers.erase(c);
        return true;
    }
    return false;
}


// Adds a cookie to the specified cookie container that will be used with future requests.
bool Steam_HTTP::SetCookie( HTTPCookieContainerHandle hCookieContainer, const char *pchHost, const char *pchUrl, const char *pchCookie )
{
    PRINT_DEBUG("SetCookie\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (!pchHost || !pchCookie) return false;
    for (auto &container : containers) {
        if (container.handle != hCookieContainer) continue;
        container.set.push_back(std::string(pchHost) + "\n" + (pchUrl ? pchUrl : "") + "\n" + pchCookie);
        return true;
    }
    return false;
}


// Set the cookie container to use for a HTTP request
bool Steam_HTTP::SetHTTPRequestCookieContainer( HTTPRequestHandle hRequest, HTTPCookieContainerHandle hCookieContainer )
{
    PRINT_DEBUG("SetHTTPRequestCookieContainer\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = unsent(hRequest);
    if (!request) return false;
    for (auto &container : containers) {
        if (container.handle != hCookieContainer) continue;
        request->cookies = hCookieContainer;
        return true;
    }
    return false;
}


// Set the extra user agent info for a request, this doesn't clobber the normal user agent, it just adds the extra info on the end
bool Steam_HTTP::SetHTTPRequestUserAgentInfo( HTTPRequestHandle hRequest, const char *pchUserAgentInfo )
{
    PRINT_DEBUG("SetHTTPRequestUserAgentInfo\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = unsent(hRequest);
    if (!request) return false;

    request->agent = pchUserAgentInfo ? pchUserAgentInfo : "";
    return true;
}


// Set that https request should require verified SSL certificate via machines certificate trust store
bool Steam_HTTP::SetHTTPRequestRequiresVerifiedCertificate( HTTPRequestHandle hRequest, bool bRequireVerifiedCertificate )
{
    PRINT_DEBUG("SetHTTPRequestRequiresVerifiedCertificate\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    // The certificate of a site is always verified here, whatever the game says.
    return unsent(hRequest) != NULL;
}


// Set an absolute timeout on the HTTP request, this is just a total time timeout different than the network activity timeout
// which can bump everytime we get more data
bool Steam_HTTP::SetHTTPRequestAbsoluteTimeoutMS( HTTPRequestHandle hRequest, uint32 unMilliseconds )
{
    PRINT_DEBUG("SetHTTPRequestAbsoluteTimeoutMS\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = unsent(hRequest);
    if (!request) return false;

    request->total_timeout = unMilliseconds;
    return true;
}


// Check if the reason the request failed was because we timed it out (rather than some harder failure)
bool Steam_HTTP::GetHTTPRequestWasTimedOut( HTTPRequestHandle hRequest, bool *pbWasTimedOut )
{
    PRINT_DEBUG("GetHTTPRequestWasTimedOut\n");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    Steam_Http_Request *request = get_request(hRequest);
    if (!request) return false;

    if (pbWasTimedOut) *pbWasTimedOut = request->timed_out;
    return true;
}
