// SPDX-FileCopyrightText: Copyright 2026 LBPPC
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// lbppc: the NpManager request table (sceNpCreateAsyncRequest ... sceNpDeleteRequest), taken out of
// np_manager.cpp so its lifecycle can be tested (tests/test_np_requests.cpp). Changes from the
// shadPS4 version (#57):
// - a slot taken again starts clean (its last result and call were kept before, so an aborted or
//   unfinished request could report the result of an earlier one);
// - aborting a request that had not finished finishes it with ABORTED, which Poll/Wait then report;
// - a second call on a finished request is refused without changing its result (it was
//   overwritten with INVALID_ARGUMENT, so the game read that instead of the real answer);
// - each finished request remembers which call answered it and for which user, so a failure can be
//   logged with its cause (the 0.1.5 logs only said "req 0x20000001: 0x80550006" 1,333 times).
// Not thread-safe: np_manager.cpp holds g_request_mutex around every use.

#include <cstdint>
#include <vector>

#include "core/libraries/np/np_error.h"

namespace Libraries::Np::NpManager {

class NpRequestTable {
public:
    static constexpr int32_t kLimit = 0x20;            // ORBIS_NP_MANAGER_REQUEST_LIMIT
    static constexpr int32_t kIdOffset = 0x20000000;   // ORBIS_NP_MANAGER_REQUEST_ID_OFFSET
    static constexpr int32_t kPollFinished = 0;

    enum class State { None, Ready, Aborted, Complete };

    struct Request {
        State state = State::None;
        bool async = false;
        int32_t result = 0;
        const char* call = nullptr; // the call that finished it (a string literal)
        int32_t user_id = -1;
    };

    // A new request id (the first is 0x20000001), or ORBIS_NP_ERROR_REQUEST_MAX.
    int32_t Create(bool async) {
        if (active_ >= kLimit) {
            return ORBIS_NP_ERROR_REQUEST_MAX;
        }
        size_t index = 0;
        while (index < requests_.size() && requests_[index].state != State::None) {
            ++index;
        }
        if (index == requests_.size()) {
            requests_.emplace_back();
        }
        requests_[index] = Request{State::Ready, async, 0, nullptr, -1};
        ++active_;
        return static_cast<int32_t>(index) + kIdOffset + 1;
    }

    // The request, whatever its state, or nullptr when there is no such request.
    Request* Find(int32_t id) {
        const int64_t index = static_cast<int64_t>(id) - kIdOffset - 1;
        if (active_ == 0 || index < 0 || index >= static_cast<int64_t>(requests_.size()) ||
            requests_[index].state == State::None) {
            return nullptr;
        }
        return &requests_[index];
    }

    // The request a call may start, or nullptr with the error in *error: not found, finished
    // (INVALID_ARGUMENT, its result kept) or aborted (ABORTED).
    Request* Begin(int32_t id, int32_t* error) {
        if (id == 0) {
            *error = ORBIS_NP_ERROR_INVALID_ARGUMENT;
            return nullptr;
        }
        Request* req = Find(id);
        if (req == nullptr) {
            *error = ORBIS_NP_ERROR_REQUEST_NOT_FOUND;
            return nullptr;
        }
        if (req->state == State::Complete) {
            *error = ORBIS_NP_ERROR_INVALID_ARGUMENT;
            return nullptr;
        }
        if (req->state == State::Aborted) {
            *error = ORBIS_NP_ERROR_ABORTED;
            return nullptr;
        }
        return req;
    }

    // Finishes the request with its result. Returns what the call returns: an async call returns
    // OK and the game reads the result with Poll/Wait; a blocking call returns the result.
    static int32_t Complete(Request& req, int32_t result, const char* call, int32_t user_id) {
        req.state = State::Complete;
        req.result = result;
        req.call = call;
        req.user_id = user_id;
        return req.async ? 0 : result;
    }

    int32_t Abort(int32_t id) {
        Request* req = Find(id);
        if (req == nullptr) {
            return ORBIS_NP_ERROR_REQUEST_NOT_FOUND;
        }
        if (req->state == State::Complete || req->state == State::Aborted) {
            return 0; // finished already: nothing to abort
        }
        req->state = State::Aborted;
        req->result = ORBIS_NP_ERROR_ABORTED;
        req->call = "sceNpAbortRequest";
        return 0;
    }

    // sceNpPollAsync / sceNpWaitAsync: kPollFinished with the result once the request finished
    // (or was aborted). Nothing runs in the background here, so a request is either finished or
    // was never started: polling one never started (not async, or no call made on it) is
    // INVALID_ID.
    int32_t Poll(int32_t id, int32_t* result) {
        Request* req = Find(id);
        if (req == nullptr) {
            return ORBIS_NP_ERROR_REQUEST_NOT_FOUND;
        }
        if (!req->async || req->state == State::Ready) {
            return ORBIS_NP_ERROR_INVALID_ID;
        }
        *result = req->result;
        return kPollFinished;
    }

    int32_t Delete(int32_t id) {
        Request* req = Find(id);
        if (req == nullptr) {
            return ORBIS_NP_ERROR_REQUEST_NOT_FOUND;
        }
        *req = Request{};
        --active_;
        return 0;
    }

    int32_t Active() const {
        return active_;
    }

private:
    std::vector<Request> requests_;
    int32_t active_ = 0;
};

} // namespace Libraries::Np::NpManager
