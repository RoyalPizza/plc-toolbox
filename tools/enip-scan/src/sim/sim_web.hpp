#pragma once

#include <string>

// The pretend adapter web pages (login: admin / secret). One kind of adapter per place.

enum class SimWebKind
{
    NO_LOGIN,
    BASIC_LOGIN,
    DIGEST_LOGIN,
    PASSWORD_CHANGE, // wants a new password before anything else
    LOGIN_FORM,      // every page leads to a login page driven by a script, as a 1734-AENTR's
    HTTPS_REDIRECT,
};

// Takes one whole HTTP request (up to its blank line) and returns the whole reply. Prints the
// request; one for a configuration page, or anything but GET, prints BAD.
std::string sim_web_answer(SimWebKind kind, int port, const std::string& request);
