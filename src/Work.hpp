#pragma once

// What makes the converter fast: threads that stay around for a whole conversion, and small lists without memory of their own.

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

namespace pix {
    // The threads of one conversion. They have a low priority, so they can use nearly the whole PC and the game still runs smoothly.
    // Work may hand out more work: whoever has nothing to do helps with it.
    class Crew {
    public:
        Crew();
        ~Crew();
        Crew(Crew const&) = delete;
        Crew& operator=(Crew const&) = delete;

        // The one that this thread belongs to, if any.
        static Crew*& current();
        int size() const { return static_cast<int>(m_threads.size()) + 1; }

        // Runs action(0) to action(count - 1) and waits for all of them.
        template <class Action>
        void run(int count, Action&& action) {
            if (count < 2 || m_threads.empty()) {
                for (int i = 0; i < count; i++) action(i);
                return;
            }
            Job job;
            job.count = count;
            job.what = const_cast<void*>(static_cast<void const*>(std::addressof(action)));
            job.call = [](void* what, int i) { (*static_cast<std::remove_reference_t<Action>*>(what))(i); };
            share(job);
        }

    private:
        struct Job {
            void (*call)(void*, int) = nullptr;
            void* what = nullptr;
            int count = 0, helpers = 0;
            std::atomic<int> next = 0;
        };
        void share(Job& job);
        void help();

        std::mutex m_lock;
        std::condition_variable m_wake, m_done;
        std::vector<Job*> m_jobs;
        std::atomic<unsigned> m_news = 0;  // goes up with every job, so that waiting threads notice without the lock
        bool m_over = false;
        std::vector<std::thread> m_threads;
        Crew* m_before = nullptr;
        int m_priority = 0;
    };

    // A list that needs no memory of its own while it is short. For the many stacks of objects, one for each pixel.
    template <class T, unsigned kInside>
    class Small {
        static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_default_constructible_v<T>);
        uint32_t m_size = 0, m_room = kInside;
        union {
            T m_inside[kInside];
            T* m_outside;
        };
        void grow() {
            T* more = new T[m_room * 2ull];
            std::memcpy(more, begin(), m_size * sizeof(T));
            if (m_room > kInside) delete[] m_outside;
            m_outside = more, m_room *= 2;
        }

    public:
        Small() {}
        ~Small() { if (m_room > kInside) delete[] m_outside; }
        Small(Small const& other) : Small() { *this = other; }
        Small(Small&& other) noexcept : m_size(other.m_size), m_room(other.m_room) {
            if (m_room > kInside) m_outside = other.m_outside;
            else std::memcpy(m_inside, other.m_inside, sizeof(m_inside));
            other.m_size = 0, other.m_room = kInside;
        }
        Small& operator=(Small const& other) {
            if (this == &other) return *this;
            m_size = 0;
            for (T const& v : other) push_back(v);
            return *this;
        }
        T* begin() { return m_room > kInside ? m_outside : m_inside; }
        T* end() { return begin() + m_size; }
        T const* begin() const { return m_room > kInside ? m_outside : m_inside; }
        T const* end() const { return begin() + m_size; }
        size_t size() const { return m_size; }
        bool empty() const { return !m_size; }
        T& operator[](size_t n) { return begin()[n]; }
        T const& operator[](size_t n) const { return begin()[n]; }
        T const& back() const { return begin()[m_size - 1]; }
        void clear() { m_size = 0; }
        void push_back(T v) {
            if (m_size == m_room) grow();
            begin()[m_size++] = v;
        }
        void insert(T const* at, T v) {
            size_t const n = static_cast<size_t>(at - begin());
            if (m_size == m_room) grow();
            T* list = begin();
            for (size_t i = m_size; i > n; i--) list[i] = list[i - 1];
            list[n] = v, m_size++;
        }
        void removeAt(size_t n) {
            T* list = begin();
            for (size_t i = n; i + 1 < m_size; i++) list[i] = list[i + 1];
            m_size--;
        }
        // Takes out a value that is in there at most once.
        void remove(T const& v) {
            T const* list = begin();
            for (size_t i = 0; i < m_size; i++) {
                if (list[i] == v) return removeAt(i);
            }
        }
    };
    using Stack = Small<int, 4>;
}
