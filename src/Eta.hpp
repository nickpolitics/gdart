#pragma once

#include <algorithm>
#include <cmath>
#include <deque>
#include <string>
#include <utility>

namespace pix {
    // Guesses how long some work still takes from how its bar has moved. Knows nothing about the game, so it can be tested outside of it.
    class Eta {
        std::deque<std::pair<double, double>> m_past;  // time and progress
        double m_time = 0, m_progress = 0, m_moved = 0, m_left = -1;

    public:
        // `progress`: 0 to 1, `passed`: seconds since the last call.
        void add(double progress, double passed) {
            m_time += passed;
            if (progress > m_progress + 1e-4) m_progress = progress, m_moved = m_time;
            m_past.push_back({m_time, m_progress});
            // Steps go at different speeds. So the last stretch counts as much as everything so far.
            double const window = std::max(3., m_time * .35);
            while (m_past.size() > 2 && m_past[1].first < m_time - window) m_past.pop_front();
            if (m_time < 2 || m_progress < .03) return;
            double const all = m_progress / m_time, span = m_time - m_past.front().first;
            double const lately = span > 0 ? (m_progress - m_past.front().second) / span : all;
            double const guess = (1 - m_progress) / ((all + lately) / 2);
            if (m_left < 0) m_left = guess;
            // Counts down on its own and drifts to what the bar says, so it does not jump around.
            else m_left = std::max(0., m_left - passed), m_left += (guess - m_left) * std::min(1., passed * .6);
        }
        double left() const { return m_left; }  // less than 0: not known yet

        static std::string clock(int seconds) {
            if (seconds < 60) return std::to_string(seconds) + " s";
            auto const rest = std::to_string(seconds % 60);
            return std::to_string(seconds / 60) + ":" + (rest.size() < 2 ? "0" : "") + rest + " min";
        }
        // Always something that changes with time, also while the bar rests on a hard step.
        std::string text() const {
            if (m_time < 2) return "";
            if (m_left < 0 || m_time - m_moved > 5) return clock(static_cast<int>(m_time)) + " so far";
            int left = static_cast<int>(std::ceil(m_left));
            if (left <= 2) return "almost done";
            if (left > 90) left = (left + 5) / 10 * 10;  // nobody knows it better than that
            return clock(left) + " left";
        }
    };
}