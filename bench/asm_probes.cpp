// Out-of-line instantiations of every queue's push/pop so their generated
// machine code can be inspected and compared (tools/asm.sh). Each probe is a
// non-inlined extern "C" function wrapping one call, for capacity 1024.
#include "adapters.hpp"

using namespace bench;

#define SPSCRB_PROBE(NAME, ADAPTER)                                                    \
  extern "C" [[gnu::noinline]] bool probe_##NAME##_push8(ADAPTER<Msg8, 1024>* q,      \
                                                         const Msg8* v) {             \
    return q->try_push(*v);                                                            \
  }                                                                                    \
  extern "C" [[gnu::noinline]] bool probe_##NAME##_pop8(ADAPTER<Msg8, 1024>* q,       \
                                                        Msg8* v) {                    \
    return q->try_pop(*v);                                                             \
  }                                                                                    \
  extern "C" [[gnu::noinline]] bool probe_##NAME##_push64(ADAPTER<Msg64, 1024>* q,    \
                                                          const Msg64* v) {           \
    return q->try_push(*v);                                                            \
  }                                                                                    \
  extern "C" [[gnu::noinline]] bool probe_##NAME##_pop64(ADAPTER<Msg64, 1024>* q,     \
                                                         Msg64* v) {                  \
    return q->try_pop(*v);                                                             \
  }

SPSCRB_PROBE(spscrb_v0, SpscrbV0)
SPSCRB_PROBE(rigtorp, Rigtorp)
SPSCRB_PROBE(folly, Folly)
SPSCRB_PROBE(boost, Boost)
SPSCRB_PROBE(moodycamel, Moodycamel)
SPSCRB_PROBE(atomic_queue, AtomicQueueNil)
SPSCRB_PROBE(atomic_queue2, AtomicQueue2)
SPSCRB_PROBE(dpdk, Dpdk)
