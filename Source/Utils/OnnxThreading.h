#pragma once

#ifdef HAVE_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <thread>

/**
 * CPU thread-pool settings shared by every ONNX Runtime session (#40).
 *
 * By default ORT's pool threads spin-wait between ops, and each session owns
 * its own pool. With several sessions (pitch, notes, vocoder, classifiers)
 * each sized to half the logical cores, a hybrid P/E-core CPU ends up with
 * dozens of spinning threads that starve the host's audio threads for
 * seconds at a time. Here the pools sleep when idle, inter-op parallelism is
 * off, and a heavy model's intra-op pool is capped.
 */
namespace OnnxThreading
{
/**
 * Intra-op threads for a heavy model on CPU: half the logical cores, at
 * least two and at most eight. More rarely helps these models and on hybrid
 * CPUs mostly lands work on efficiency cores.
 */
inline int defaultIntraOpThreads()
{
  const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
  return static_cast<int>(std::clamp(cores / 2, 2u, 8u));
}

/** The fast cores but one where the system tells them apart (Apple), at least `otherwise`: for one long job while nothing else runs. */
inline int fastCores(int otherwise)
{
#ifdef __APPLE__
  int count = 0;
  size_t size = sizeof(count);
  if (sysctlbyname("hw.perflevel0.physicalcpu", &count, &size, nullptr, 0) == 0 && count > 1)
    return std::max(otherwise, std::min(count - 1, 12));
#endif
  return otherwise;
}

/**
 * Sizes a session's pools and stops them spinning. GPU-backed sessions pass
 * one thread: the work runs on the device.
 */
inline void configure(Ort::SessionOptions &options, int intraOpThreads)
{
  options.SetIntraOpNumThreads(intraOpThreads);
  options.SetInterOpNumThreads(1);
  options.AddConfigEntry("session.intra_op.allow_spinning", "0");
  options.AddConfigEntry("session.inter_op.allow_spinning", "0");
}
} // namespace OnnxThreading
#endif
