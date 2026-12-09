#ifndef P_HTTP_COOKIE_INTERNAL_H
#define P_HTTP_COOKIE_INTERNAL_H
int phttp_cookie_request_pin(PHttpCookieJarHandle jar, int acquire);
void phttp_cookie_receive(PHttpCookieJarHandle jar, const PHttpCookieContext* context,
        const char* headers, unsigned int bytes);
#endif
