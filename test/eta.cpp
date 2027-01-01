// Checks the time that is shown next to the bar while something is converted.
#include "../src/Eta.hpp"

#include <cstdio>

int main() {
    int wrong = 0;
    auto check = [&](bool fine, char const* what, double value) {
        if (!fine) wrong++;
        std::printf("%s %s (%.1f)\n", fine ? "ok   " : "WRONG", what, value);
    };
    constexpr double kStep = 1. / 60;
    {
        pix::Eta eta;
        double worst = 0;
        for (double t = 0; t < 40; t += kStep) {
            eta.add(t / 40, kStep);
            if (t > 5) worst = std::max(worst, std::abs(eta.left() - (40 - t)));
        }
        check(worst < 2, "even work: seconds off at most", worst);
    }
    {
        // Twice as fast in the first half.
        pix::Eta eta;
        double worst = 0, before = -1, jump = 0;
        for (double t = 0; t < 60; t += kStep) {
            eta.add(t < 20 ? t / 40 : .5 + (t - 20) / 80, kStep);
            if (t > 35) worst = std::max(worst, std::abs(eta.left() - (60 - t)));
            if (before >= 0) jump = std::max(jump, std::abs(eta.left() - before));
            before = eta.left();
        }
        check(worst < 12, "uneven work: seconds off at most after a while", worst);
        check(jump < 1, "never jumps by more than", jump);
    }
    {
        // Rests for 20 seconds. Has to keep changing all the time.
        pix::Eta eta;
        std::string last;
        double still = 0, most = 0;
        for (double t = 0; t < 30; t += kStep) {
            eta.add(std::min(t, 10.) / 20, kStep);
            still = eta.text() == last ? still + kStep : 0, last = eta.text();
            if (t > 3) most = std::max(most, still);
        }
        check(most < 4, "a resting bar: longest time with the same text", most);
        check(last.find("so far") != std::string::npos, "a resting bar tells how long it has been", 0);
    }
    check(pix::Eta::clock(59) == "59 s" && pix::Eta::clock(65) == "1:05 min" && pix::Eta::clock(600) == "10:00 min", "times are written right", 0);
    std::printf("etatest: %s\n", wrong ? "FAILED" : "all checks passed");
    return wrong != 0;
}