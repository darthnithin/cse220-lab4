/* Online PC/line delta prefetcher using only the existing HWP callback API. */
#include "prefetcher/pref_pcdelta.h"
#include "prefetcher/pref_pcdelta.param.h"
#include "prefetcher/pcdelta_core.h"
#include "globals/assert.h"
#include "globals/global_defs.h"
#include "globals/global_vars.h"
#include "globals/utils.h"
#include "core.param.h"
#include "memory/memory.param.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct { Pcd_State state; HWP_Info* info; HWP_Type destination; uns8 proc; } Pcd_Instance;
static Pcd_Instance* dcache_instances;
static Pcd_Instance* mlc_instances;
static size_t total_hardware_bytes;

static int issue(void* opaque, uint64_t line) {
  Pcd_Instance* instance=(Pcd_Instance*)opaque;
  return pref_addto_dest_req_queue(instance->proc,instance->destination,(Addr)line,instance->info->id);
}
static void observe(Pcd_Instance* instances, uns8 proc, Addr line, Addr pc, int hit) {
  if (!instances || !pc || pc==(Addr)-1) return;
  pcd_observe(&instances[proc].state,(uint64_t)(line>>LOG2(DCACHE_LINE_SIZE)),(uint64_t)pc,hit,issue,&instances[proc]);
}
static Pcd_Instance* create(HWP* hwp, Pref_Train_Level level, const Pcd_Config* config) {
  Pcd_Instance* instances=(Pcd_Instance*)calloc(NUM_CORES,sizeof(*instances));
  ASSERTM(0,instances!=NULL,"PCDELTA instance allocation failed\n");
  for (uns i=0;i<NUM_CORES;++i) {
    int initialized=pcd_init(&instances[i].state,config);
    ASSERTU(i,initialized);
    instances[i].info=hwp->hwp_info;instances[i].proc=(uns8)i;
    instances[i].destination=pref_hwp_instance_dest(hwp,level);
  }
  return instances;
}
void pref_pcdelta_init(HWP* hwp) {
  if (!pref_hwp_enabled(hwp)) return;
  Pcd_Config config={PREF_PCDELTA_ENTRIES,PREF_PCDELTA_PATTERNS,PREF_PCDELTA_DEGREE,
    PREF_PCDELTA_DISTANCE,PREF_PCDELTA_CONFIDENCE,PREF_PCDELTA_MAX_DELTA,PREF_PCDELTA_MODE,
    PREF_PCDELTA_SAME_PAGE,4096/DCACHE_LINE_SIZE,PREF_PCDELTA_DUPLICATE_WINDOW};
  ASSERTM(0,DCACHE_LINE_SIZE==64,"PCDELTA requires the Golden Cove 64B cache line\n");
  ASSERTM(0,pcd_config_valid(&config),"PCDELTA parameters out of supported bounds\n");
  ASSERTM(0,!pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UL1),"PCDELTA supports only DCACHE/MLC training\n");
  uns instances=pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_DCACHE)+pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UMLC);
  total_hardware_bytes=pcd_hardware_bytes(&config)*instances*NUM_CORES;
  /* Reserve at least 64KiB for retained baseline metadata and framework queues. */
  ASSERTM(0,total_hardware_bytes<=192*1024,"PCDELTA combined new state exceeds 192KiB safety cap\n");
  if (pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_DCACHE)) dcache_instances=create(hwp,PREF_TRAIN_LEVEL_DCACHE,&config);
  if (pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UMLC)) mlc_instances=create(hwp,PREF_TRAIN_LEVEL_UMLC,&config);
  hwp->hwp_info->enabled=TRUE;
}
void pref_pcdelta_dl0_miss(Addr line, Addr pc) { observe(dcache_instances,0,line,pc,0); }
void pref_pcdelta_dl0_hit(Addr line, Addr pc) { observe(dcache_instances,0,line,pc,1); }
void pref_pcdelta_umlc_miss(uns8 proc, Addr line, Addr pc, uns32 history) { (void)history;observe(mlc_instances,proc,line,pc,0); }
void pref_pcdelta_umlc_hit(uns8 proc, Addr line, Addr pc, uns32 history) { (void)history;observe(mlc_instances,proc,line,pc,1); }
void pref_pcdelta_per_core_done(uns proc_id) {
  char name[80];snprintf(name,sizeof(name),"pcdelta.%u.json",proc_id);
  FILE* out=fopen(name,"w");if (!out) return;
  fprintf(out,"{\"schema\":1,\"scope\":\"cumulative including warmup\",\"total_new_hardware_bytes\":%lu,\"instances\":[",(unsigned long)total_hardware_bytes);
  Pcd_Instance* levels[2]={dcache_instances,mlc_instances};int written=0;
  for (unsigned i=0;i<2;++i) if (levels[i]) {
    const Pcd_State* state=&levels[i][proc_id].state;const Pcd_Counters* c=&state->counters;
    fprintf(out,"%s{\"training\":\"%s\",\"mode\":%u,\"observations\":%llu,\"same_line\":%llu,\"predictions\":%llu,\"enqueued\":%llu,\"queue_full\":%llu,\"duplicates\":%llu,\"boundary\":%llu}",written++?",":"",i?"MLC":"DCACHE",state->config.mode,(unsigned long long)c->observations,(unsigned long long)c->same_line,(unsigned long long)c->predictions,(unsigned long long)c->enqueued,(unsigned long long)c->queue_full,(unsigned long long)c->duplicates,(unsigned long long)c->boundary);
  }
  fprintf(out,"]}\n");fclose(out);
}
