#include <entropy/shannon_entropy.h>
#include <entropy/byte_histogram.h>
#include <entropy/file_scanner.h>
#include <stdexcept>
#include <cassert>

using namespace entropy;
using namespace std;

std::shared_ptr<std::atomic<bool>> ShannonEncryptionChecker::interrupt_flag()
{
    static const std::shared_ptr<std::atomic<bool>> flag = std::make_shared<std::atomic<bool>>(false);
    return flag;
}

std::map<ShannonEncryptionChecker::InformationEntropyEstimation, std::string> 
ShannonEncryptionChecker::entropy_string_description_ = {
    { Plain , "Plain"},
    { Binary , "Binary" },
    { Encrypted , "Encrypted" },
    { Unknown , "Unknown" } };

ShannonEncryptionChecker::ShannonEncryptionChecker()
{
    assert(entropy_string_description_.size() == EntropyLevelSize);
}

ShannonEncryptionChecker::ShannonEncryptionChecker(ThresholdPolicy policy, double safety_factor)
    : policy_(policy), safety_factor_(safety_factor)
{
    if (!(safety_factor > 0.0) || !std::isfinite(safety_factor)) {
        throw std::invalid_argument("safety_factor must be finite and positive");
    }
    assert(entropy_string_description_.size() == EntropyLevelSize);
}

void ShannonEncryptionChecker::interrupt()
{
    interrupt_flag()->store(true);
}

std::string ShannonEncryptionChecker::get_information_description(InformationEntropyEstimation ent) const
{
    std::string descr = entropy_string_description_[ent];
    
    // all descriptions must be provided!
    assert(!descr.empty());
    return descr;
}

size_t ShannonEncryptionChecker::min_compressed_size(double entropy, size_t sequence_size) const
{
    const uint64_t size64 = static_cast<uint64_t>(sequence_size);
    return static_cast<size_t>((entropy * static_cast<double>(size64)) / 8);
}

double entropy::ShannonEncryptionChecker::get_file_entropy(const std::string& file_path) const
{
    return read_file_histogram(file_path).entropy();
}


void ShannonEncryptionChecker::set_callback(callback_t callback)
{
    callback_ = callback;
}

double ShannonEncryptionChecker::get_sequence_entropy(const uint8_t* sequence_start, size_t sequence_size) const
{
    return read_stream_histogram(sequence_start, sequence_size).entropy();
}

ShannonEncryptionChecker::InformationEntropyEstimation
ShannonEncryptionChecker::information_entropy_estimation(double entropy, size_t sequence_size) const
{
    // NaN and negative values (e.g. the -1.0 kernel error value) fail every comparison below
    // or the explicit range check, so they are Unknown and never Encrypted.
    if (std::isnan(entropy) || entropy < 0.0) {
        return Unknown;
    }
    // entropy > 6.0 also guards tiny samples, where the Miller-Madow threshold exceeds 2 bits.
    if (entropy > 6.0 && (8.0 - entropy) < randomness_threshold(sequence_size)) {
        return Encrypted;
    }
    if (entropy > 6.0) {
        return Binary;
    }
    return Plain;
}

ByteHistogram ShannonEncryptionChecker::read_file_histogram(const std::string& file_path) const
{
    // a zero-sized file yields an empty histogram (entropy 0.0)
    ScanOptions options;
    options.cancel = interrupt_flag();
    if (callback_) {
        const callback_t cb = callback_;
        options.progress = [cb](uint64_t done, uint64_t) { cb(done); };
    }

    ScanResult result = scan_file(file_path, options);
    if (result.status == ScanStatus::Cancelled) {
        throw scan_cancelled();
    }
    if (result.status != ScanStatus::Ok) {
        throw std::runtime_error("cannot read file");
    }
    return result.histogram;
}

ByteHistogram ShannonEncryptionChecker::read_stream_histogram(const uint8_t* sequence_start, size_t sequence_size) const
{
    ByteHistogram histogram;
    const std::shared_ptr<std::atomic<bool>> interrupted = interrupt_flag();
    if (interrupted->load(std::memory_order_relaxed)) {
        throw scan_cancelled();
    }
    if (0 == sequence_size) {
        return histogram;
    }

    if (callback_) {
        // deprecated per-byte progress contract: the callback sees every byte
        uintmax_t counter{};
        for (size_t i = 0; i < sequence_size; ++i) {
            if (interrupted->load(std::memory_order_relaxed)) {
                throw scan_cancelled();
            }
            callback_(++counter);
            histogram.update(sequence_start[i]);
        }
        return histogram;
    }

    // no callback: bulk update, observing the cancel flag between blocks
    for (size_t offset = 0; offset < sequence_size; offset += MAX_BUFFER_SIZE) {
        if (interrupted->load(std::memory_order_relaxed)) {
            throw scan_cancelled();
        }
        const size_t block = std::min(MAX_BUFFER_SIZE, sequence_size - offset);
        histogram.update(sequence_start + offset, block);
    }
    return histogram;
}

double ShannonEncryptionChecker::randomness_threshold(size_t sample_size) const
{
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    const bool legacy = (policy_ == ThresholdPolicy::LegacyThreshold);
#if defined(_MSC_VER)
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif
    if (legacy) {
        return legacy_table_threshold(sample_size);
    }
    // Expected plug-in bias for 256 symbols: (K - 1) / (2 N ln 2) bits, K = 256.
    const double n = sample_size == 0 ? 1.0 : static_cast<double>(sample_size);
    constexpr double kLn2 = 0.69314718055994530942;
    return safety_factor_ * 255.0 / (2.0 * n * kLn2);
}

double ShannonEncryptionChecker::legacy_table_threshold(size_t sample_size)
{
    if (sample_size < (1024 * 1024)) {
        return 0.001;
    }
    if (sample_size < (1024 * 1024 * 64)) {
        return 0.0001;
    }
    if (sample_size < (1024 * 1024 * 512)) {
        return 0.00001;
    }
    return 0.000001;
}


