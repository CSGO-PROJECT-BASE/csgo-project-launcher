// Compares a password so the time it takes gives nothing away.

#pragma once

#include <string>

namespace cs {

// 17 Dec 2026: compares a password someone sent with the real one in the same
// time whatever the guess, so how long the answer takes says nothing about
// how much of the guess was right. Used for the shared service password
// (api_token) in the inventory, auction, cup, duel and team services, the
// same way host_runtime.cpp already checks the Discord bot's password.
inline bool secret_matches(const std::string& sent, const std::string& real)
{
    if (sent.size() != real.size()) {
        return false;
    }
    unsigned char difference = 0;
    for (std::size_t i = 0; i < sent.size(); ++i) {
        difference |= static_cast<unsigned char>(sent[i] ^ real[i]);
    }
    return difference == 0;
}

}  // namespace cs
