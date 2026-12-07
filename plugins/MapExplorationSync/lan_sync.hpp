#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <winhttp.h>

#include <cstdint>
#include <string>
#include <string_view>

#pragma comment(lib, "winhttp.lib")

namespace apbridge {

inline std::wstring Utf8ToWide(const std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
            static_cast<int>(text.size()), result.data(), size) != size) return {};
    return result;
}

// Calls APbetterMap's authenticated LAN endpoint.  The host applies the
// action and saves it exactly as if the phone page had marked the point.
inline bool PostDone(const std::string& token, int port, std::string_view region,
                     std::string_view point_id, int& status, std::string& error) {
    status = 0;
    error.clear();
    if (token.empty() || port <= 0 || port > 65535) {
        error = "APbetterMap token/port unavailable";
        return false;
    }
    HINTERNET session = WinHttpOpen(L"APbetterMapProgressBridge/1.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        error = "WinHttpOpen failed";
        return false;
    }
    WinHttpSetTimeouts(session, 1200, 1200, 1200, 1800);
    const auto host = Utf8ToWide("127.0.0.1");
    HINTERNET connection = host.empty() ? nullptr :
        WinHttpConnect(session, host.c_str(), static_cast<INTERNET_PORT>(port), 0);
    if (!connection) {
        WinHttpCloseHandle(session);
        error = "WinHttpConnect failed";
        return false;
    }
    const std::string path = "/api/done?k=" + token;
    const auto wide_path = Utf8ToWide(path);
    HINTERNET request = wide_path.empty() ? nullptr :
        WinHttpOpenRequest(connection, L"POST", wide_path.c_str(), nullptr,
                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!request) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        error = "WinHttpOpenRequest failed";
        return false;
    }
    std::string body = "{\"region\":\"";
    body += region;
    body += "\",\"id\":\"";
    body += point_id;
    body += "\",\"done\":true}";
    const auto wide_headers = Utf8ToWide("Content-Type: application/json\r\n");
    const BOOL sent = WinHttpSendRequest(request,
        wide_headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : wide_headers.c_str(),
        wide_headers.empty() ? 0 : static_cast<DWORD>(-1L),
        body.data(), static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0);
    bool ok = false;
    if (sent && WinHttpReceiveResponse(request, nullptr)) {
        DWORD value{};
        DWORD size = sizeof(value);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &value, &size, WINHTTP_NO_HEADER_INDEX)) {
            status = static_cast<int>(value);
            ok = status == 200 || status == 202;
            if (!ok) error = "HTTP " + std::to_string(status);
        } else {
            error = "status query failed";
        }
    } else {
        const auto code = GetLastError();
        error = "HTTP send failed " + std::to_string(code);
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}

inline bool ReadResponseBody(HINTERNET request, std::string& body, DWORD maximum = 65536) {
    body.clear();
    char buffer[4096];
    for (;;) {
        DWORD read{};
        if (!WinHttpReadData(request, buffer, sizeof(buffer), &read)) return false;
        if (!read) return true;
        if (body.size() + read > maximum) return false;
        body.append(buffer, read);
    }
}

// Health probe for the APbetterMap LAN page.  A 200 means the endpoint is
// reachable with this token; 403 means the token/query was rejected.
inline bool GetState(const std::string& token, int port, int& status,
                     std::string& body, std::string& error) {
    status = 0;
    body.clear();
    error.clear();
    if (token.empty() || port <= 0 || port > 65535) {
        error = "APbetterMap token/port unavailable";
        return false;
    }
    HINTERNET session = WinHttpOpen(L"APbetterMapProgressBridge/1.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        error = "WinHttpOpen failed";
        return false;
    }
    WinHttpSetTimeouts(session, 1200, 1200, 1200, 1800);
    const auto host = Utf8ToWide("127.0.0.1");
    HINTERNET connection = host.empty() ? nullptr :
        WinHttpConnect(session, host.c_str(), static_cast<INTERNET_PORT>(port), 0);
    if (!connection) {
        WinHttpCloseHandle(session);
        error = "WinHttpConnect failed";
        return false;
    }
    const std::string path = "/api/state?k=" + token;
    const auto wide_path = Utf8ToWide(path);
    HINTERNET request = wide_path.empty() ? nullptr :
        WinHttpOpenRequest(connection, L"GET", wide_path.c_str(), nullptr,
                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!request) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        error = "WinHttpOpenRequest failed";
        return false;
    }
    bool ok = false;
    if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr)) {
        DWORD value{};
        DWORD size = sizeof(value);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &value, &size, WINHTTP_NO_HEADER_INDEX)) {
            status = static_cast<int>(value);
            ok = status == 200;
            if (!ok) error = "HTTP " + std::to_string(status);
            else if (!ReadResponseBody(request, body)) error = "response body read failed";
        } else {
            error = "status query failed";
        }
    } else {
        error = "HTTP send failed " + std::to_string(GetLastError());
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}

}  // namespace apbridge
