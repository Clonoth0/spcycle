#pragma once
#include <memory>
#ifdef M5_NATIVE
#include <cstdio>
#include <cstdlib>
#include <vector>
namespace probe {
std::vector<std::weak_ptr<void>> objects;
int destroyed, rounds, deliveries, checkpoints;
void bits() {
    for (auto& w : objects) std::printf("%d ", !w.expired());
}
void finish() {
    if (checkpoints != 1) std::abort();
    std::printf("%d %d ", rounds, deliveries);
    bits();
    std::printf("%d\n", destroyed);
}
}
#define COUNT(T) ~T() { ++probe::destroyed; }
#define WATCH(p) probe::objects.emplace_back(p)
#define STEP() ++probe::rounds
#define HIT() ++probe::deliveries
#define SAMPLE() ++probe::checkpoints; probe::bits()
#define FINISH() probe::finish()
#else
#define COUNT(T)
#define WATCH(p)
#define STEP()
#define HIT()
#define SAMPLE()
#define FINISH()
#endif
