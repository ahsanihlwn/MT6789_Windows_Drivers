/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Bounded completion fast path. The caller retains the original slow wait,
 * whole-operation deadline, DMA ownership and failure/quarantine policy.
 */
#ifndef MTK_UFSHCI_POLL_PREFIX_H
#define MTK_UFSHCI_POLL_PREFIX_H
typedef unsigned long long MTK_UFSHCI_POLL_U64;
typedef struct {
  MTK_UFSHCI_POLL_U64 Calls,FastCompletions,Fallbacks,StallCalls,FastTicks,MaxFastTicks;
} MTK_UFSHCI_POLL_STATS;
typedef struct {
  void *Context;
  int (*Done)(void *);
  MTK_UFSHCI_POLL_U64 (*Now)(void *);
  void (*Stall)(void *,unsigned);
} MTK_UFSHCI_POLL_IO;
#define MTK_UFSHCI_POLL_BUDGET_US 1000U
#define MTK_UFSHCI_POLL_STEP_US 5U
#define MTK_UFSHCI_POLL_LIMIT (MTK_UFSHCI_POLL_BUDGET_US/MTK_UFSHCI_POLL_STEP_US)
static int MtkUfshciPollPrefix(const MTK_UFSHCI_POLL_IO *Io,MTK_UFSHCI_POLL_U64 Frequency,MTK_UFSHCI_POLL_STATS *Stats) {
  MTK_UFSHCI_POLL_U64 Start,Ticks,Elapsed;unsigned N;
  if(!Io || !Io->Done || !Io->Now || !Io->Stall || !Stats ||
     Frequency<1000 || Frequency>10000000000ULL) return 0;
  ++Stats->Calls;Start=Io->Now(Io->Context);
  Ticks=(Frequency*MTK_UFSHCI_POLL_BUDGET_US+999999ULL)/1000000ULL;
  for(N=0;N<=MTK_UFSHCI_POLL_LIMIT;++N) {
    if(Io->Done(Io->Context)) {
      Elapsed=Io->Now(Io->Context)-Start;
      ++Stats->FastCompletions;Stats->FastTicks+=Elapsed;
      if(Elapsed>Stats->MaxFastTicks) Stats->MaxFastTicks=Elapsed;
      return 1;
    }
    if(N==MTK_UFSHCI_POLL_LIMIT || Io->Now(Io->Context)-Start>=Ticks) break;
    Io->Stall(Io->Context,MTK_UFSHCI_POLL_STEP_US);++Stats->StallCalls;
  }
  ++Stats->Fallbacks;return 0;
}
#endif
