// SPDX-FileCopyrightText: Copyright 2026 LBPPC
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// lbppc: answers for sceNpLookupNpId kept for a while (#57). LBP3 looks up the online name of every
// level author and player it shows (pod, level lists, comments), the same names again and again,
// and does it with the synchronous call: each lookup held the game thread for a round trip to
// shadNet. Most names Refresh shows are not shadNet accounts: of its 18,179 users, 17,173 are
// "!name" accounts (imported players), which are not valid online IDs at all, and the rest of the
// not-found ones are players who never signed in to LBPPC. One 0.1.5 session sent 3,772 lookups,
// 3,768 of them for 53 names that never resolved.
//
// So: a name that cannot be an online ID (3 to 16 letters, digits, '-' or '_', as shadNet and PSN
// allow) is answered "no such user" at once without asking the server, and the server's definite
// answers (found, not found) are kept: found for an hour, not found for 5 minutes (a player can
// sign up meanwhile). Names compare without case, as shadNet's accounts do. Errors (signed out, no
// reply) are not kept.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace Libraries::Np::NpUtility {

inline bool IsPossibleOnlineId(std::string_view name) {
    if (name.size() < 3 || name.size() > 16) {
        return false;
    }
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

class LookupCache {
public:
    using Clock = std::chrono::steady_clock;

    struct Answer {
        int32_t result;            // ORBIS_OK or the "no such user" code
        std::string canonical;     // the account's own spelling (found only)
    };

    static constexpr std::chrono::seconds kFoundFor{3600};
    static constexpr std::chrono::seconds kNotFoundFor{300};
    static constexpr std::size_t kMaxEntries = 2048;

    std::optional<Answer> Find(std::string_view name, Clock::time_point now) {
        std::lock_guard lock(mutex_);
        const auto it = entries_.find(Key(name));
        if (it == entries_.end()) {
            return std::nullopt;
        }
        if (now >= it->second.expires) {
            entries_.erase(it);
            return std::nullopt;
        }
        ++hits_;
        return it->second.answer;
    }

    // found: the server knows the name (canonical is its spelling); otherwise it answered not found.
    void Store(std::string_view name, bool found, std::string canonical, int32_t result,
               Clock::time_point now) {
        std::lock_guard lock(mutex_);
        if (entries_.size() >= kMaxEntries) {
            DropExpiredOrOldest(now);
        }
        Entry& e = entries_[Key(name)];
        e.answer = Answer{result, found ? std::move(canonical) : std::string()};
        e.expires = now + (found ? kFoundFor : kNotFoundFor);
    }

    std::size_t Size() const {
        std::lock_guard lock(mutex_);
        return entries_.size();
    }

    unsigned long long Hits() const {
        std::lock_guard lock(mutex_);
        return hits_;
    }

private:
    struct Entry {
        Answer answer;
        Clock::time_point expires;
    };

    static std::string Key(std::string_view name) {
        std::string key(name);
        for (char& c : key) {
            if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            }
        }
        return key;
    }

    void DropExpiredOrOldest(Clock::time_point now) {
        auto oldest = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (now >= it->second.expires) {
                it = entries_.erase(it);
                continue;
            }
            if (oldest == entries_.end() || it->second.expires < oldest->second.expires) {
                oldest = it;
            }
            ++it;
        }
        if (entries_.size() >= kMaxEntries && oldest != entries_.end()) {
            entries_.erase(oldest);
        }
    }

    mutable std::mutex mutex_;
    std::map<std::string, Entry> entries_;
    unsigned long long hits_ = 0;
};

} // namespace Libraries::Np::NpUtility
