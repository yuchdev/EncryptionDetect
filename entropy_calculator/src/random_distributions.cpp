#include <entropy_calculator/random_distributions.h>
#include <iostream>
#include <cmath>
#include <random>
#include <functional>
#include <algorithm>


std::vector<uint8_t> entropy::generate_uniform_distribution(std::size_t sequence_size)
{
    std::vector<uint8_t> random_sequence;
    std::random_device rnd_device;

    // Diagnostic on stderr: stdout carries only the report (text or JSON).
    std::cerr << "Random device provided entropy: " << rnd_device.entropy() << '\n';

    std::mt19937 mersenne_engine(rnd_device());
    std::uniform_int_distribution<unsigned> dist(0, 255);

    auto gen = std::bind(dist, mersenne_engine);
    random_sequence.resize(sequence_size);
    std::generate(random_sequence.begin(), random_sequence.end(), gen);
    return random_sequence;
}

std::vector<uint8_t> entropy::generate_normal_distribution(std::size_t sequence_size, double mean, double std_dev)
{
    std::vector<uint8_t> random_sequence;
    std::default_random_engine generator;
    std::normal_distribution<double> distribution(mean, std_dev);

    auto gen = std::bind(distribution, generator);

    random_sequence.resize(sequence_size);
    std::generate(random_sequence.begin(), random_sequence.end(), [&gen]() { 
        // mean/std_dev are in byte units: round and clamp instead of scaling
        // (the former `* 255` overflowed uint8_t, which is undefined behaviour).
        const double v = std::min(255.0, std::max(0.0, std::round(gen())));
        return static_cast<uint8_t>(v);
    });
    return random_sequence;
}
