// Суточная квота на POST /sync/blobs (wallet-api#81). Blob'ы ничьи (см.
// schema/table/blob.sql), поэтому ограничить место, занятое пользователем, по
// базе нельзя — считаем его загрузки. Счётчик в памяти: процесс у контура один,
// перезапуск обнуляет; это защита от заливки базы, а не учёт.
#pragma once

#include <chrono>
#include <cstddef>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>

namespace blob_quota {

using Clock = std::chrono::steady_clock;

inline constexpr const char* kExceededError = "blob_quota_exceeded";

// Самый большой законный случай — первая отправка своих иконок с телефона:
// 144 штуки (инцидент 2026-10-11), по десятки-сотни КБ.
struct Limits {
    std::size_t count = 500;
    std::size_t bytes = 100u * 1024 * 1024;
    std::chrono::seconds window = std::chrono::hours(24);
};

class Quota {
public:
    explicit Quota(Limits limits = {}) : limits_(limits) {}

    // Занимает место до записи в базу, чтобы параллельные загрузки не обошли
    // предел. 0 — можно; иначе — через сколько секунд окно откроется снова.
    long reserve(const std::string& user_id, std::size_t bytes, Clock::time_point now = Clock::now()) {
        std::lock_guard<std::mutex> lock(mutex_);
        drop_expired(now);
        Usage& u = usage_.try_emplace(user_id, Usage{now, 0, 0}).first->second;
        if (u.count + 1 > limits_.count || u.bytes + bytes > limits_.bytes) {
            auto left = std::chrono::duration_cast<std::chrono::seconds>(u.started + limits_.window - now).count();
            return left > 0 ? static_cast<long>(left) : 1;
        }
        ++u.count;
        u.bytes += bytes;
        return 0;
    }

    // Новых байт в хранилище не появилось (дубль или ошибка) — вернуть место.
    void refund(const std::string& user_id, std::size_t bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = usage_.find(user_id);
        if (it == usage_.end()) return; // окно успело закрыться
        Usage& u = it->second;
        if (u.count > 0) --u.count;
        u.bytes -= bytes < u.bytes ? bytes : u.bytes;
    }

    std::size_t tracked_users() {
        std::lock_guard<std::mutex> lock(mutex_);
        return usage_.size();
    }

private:
    struct Usage {
        Clock::time_point started;
        std::size_t count;
        std::size_t bytes;
    };

    void drop_expired(Clock::time_point now) {
        for (auto it = usage_.begin(); it != usage_.end();) {
            it = now - it->second.started >= limits_.window ? usage_.erase(it) : std::next(it);
        }
    }

    Limits limits_;
    std::mutex mutex_;
    std::unordered_map<std::string, Usage> usage_;
};

} // namespace blob_quota
