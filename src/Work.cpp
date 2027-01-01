#include "Work.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <immintrin.h>

namespace pix {
Crew*& Crew::current() {
    thread_local Crew* crew = nullptr;
    return crew;
}

Crew::Crew() : m_before(current()), m_priority(GetThreadPriority(GetCurrentThread())) {
    current() = this;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    // All but one, for the game.
    int const most = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 2u, 17u)) - 1;
    for (int n = 1; n < most; n++) m_threads.emplace_back([this] { help(); });
}

Crew::~Crew() {
    {
        std::lock_guard hold(m_lock);
        m_over = true, m_news++;
    }
    m_wake.notify_all();
    for (auto& thread : m_threads) thread.join();
    current() = m_before;
    if (m_priority != THREAD_PRIORITY_ERROR_RETURN) SetThreadPriority(GetCurrentThread(), m_priority);
}

void Crew::share(Job& job) {
    {
        std::lock_guard hold(m_lock);
        m_jobs.push_back(&job), m_news++;
    }
    m_wake.notify_all();
    for (int i; (i = job.next++) < job.count;) job.call(job.what, i);
    std::unique_lock hold(m_lock);
    std::erase(m_jobs, &job);  // nobody can start on it anymore
    m_done.wait(hold, [&] { return !job.helpers; });
}

void Crew::help() {
    current() = this;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_lock hold(m_lock);
    while (!m_over) {
        // The latest first: others wait for it before they can go on.
        Job* job = nullptr;
        for (size_t n = m_jobs.size(); n-- > 0 && !job;) {
            if (m_jobs[n]->next < m_jobs[n]->count) job = m_jobs[n];
        }
        if (job) {
            job->helpers++;
            hold.unlock();
            for (int i; (i = job->next++) < job->count;) job->call(job->what, i);
            hold.lock();
            if (!--job->helpers) m_done.notify_all();
            continue;
        }
        // Often there is more to do in a moment, and waking up takes longer than waiting for it.
        unsigned const seen = m_news;
        hold.unlock();
        for (int n = 0; n < 1500 && m_news == seen; n++) _mm_pause();
        hold.lock();
        if (m_news == seen) m_wake.wait(hold, [&] { return m_over || m_news != seen; });
    }
}
}
