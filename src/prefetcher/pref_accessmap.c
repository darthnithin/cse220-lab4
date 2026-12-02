/* AMPM-inspired bounded access maps using only existing HWP demand callbacks. */
#include "prefetcher/pref_accessmap.h"
#include "prefetcher/pref_accessmap.param.h"
#include "prefetcher/accessmap_core.h"
#include "globals/assert.h"
#include "globals/global_defs.h"
#include "globals/global_vars.h"
#include "globals/utils.h"
#include "core.param.h"
#include "memory/memory.param.h"
#include <stdio.h>
#include <stdlib.h>
typedef struct { Am_State state; HWP_Info* info; HWP_Type destination; uns8 proc; } Am_Instance;
static Am_Instance* dcache_instances;
static Am_Instance* mlc_instances;
static size_t total_hardware_bytes;
static int issue(void* opaque, uint64_t line) {
  Am_Instance* i=(Am_Instance*)opaque;
  return pref_addto_dest_req_queue(i->proc,i->destination,(Addr)line,i->info->id);
}
static void observe(Am_Instance* instances, uns8 proc, Addr line, int hit) {
  if (!instances) return;
  am_observe(&instances[proc].state,(uint64_t)(line>>LOG2(DCACHE_LINE_SIZE)),hit,issue,&instances[proc]);
}
static Am_Instance* create(HWP* hwp, Pref_Train_Level level, const Am_Config* config) {
  Am_Instance* instances=(Am_Instance*)calloc(NUM_CORES,sizeof(*instances));
  ASSERTM(0,instances!=NULL,"ACCESSMAP instance allocation failed\n");
  for (uns i=0;i<NUM_CORES;++i) {
    int initialized=am_init(&instances[i].state,config);
    ASSERTU(i,initialized);
    instances[i].info=hwp->hwp_info;instances[i].proc=(uns8)i;
    instances[i].destination=pref_hwp_instance_dest(hwp,level);
  }
  return instances;
}
void pref_accessmap_init(HWP* hwp) {
  if (!pref_hwp_enabled(hwp)) return;
  Am_Config config={PREF_ACCESSMAP_REGIONS,PREF_ACCESSMAP_REGION_LINES,
    PREF_ACCESSMAP_DEGREE,PREF_ACCESSMAP_DISTANCE,PREF_ACCESSMAP_EVIDENCE,
    PREF_ACCESSMAP_MAX_STRIDE,PREF_ACCESSMAP_SAME_PAGE,PREF_ACCESSMAP_ADMIT_HITS,
    PREF_ACCESSMAP_DUPLICATE_WINDOW};
  ASSERTM(0,NUM_CORES==1,"ACCESSMAP DC callback integration is single-core only\n");
  ASSERTM(0,DCACHE_LINE_SIZE==64,"ACCESSMAP requires Golden Cove 64B lines\n");
  ASSERTM(0,am_config_valid(&config),"ACCESSMAP parameter bounds exceeded\n");
  ASSERTM(0,!pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UL1),"ACCESSMAP supports only DCACHE/MLC training\n");
  uns instances=pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_DCACHE)+pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UMLC);
  total_hardware_bytes=am_hardware_bytes(&config)*instances*NUM_CORES;
  ASSERTM(0,total_hardware_bytes<=64*1024,"ACCESSMAP state exceeds64KiB safety cap\n");
  if (pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_DCACHE)) dcache_instances=create(hwp,PREF_TRAIN_LEVEL_DCACHE,&config);
  if (pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UMLC)) mlc_instances=create(hwp,PREF_TRAIN_LEVEL_UMLC,&config);
  hwp->hwp_info->enabled=TRUE;
}
void pref_accessmap_dl0_miss(Addr line, Addr pc) { (void)pc;observe(dcache_instances,0,line,0); }
void pref_accessmap_dl0_hit(Addr line, Addr pc) { (void)pc;observe(dcache_instances,0,line,1); }
void pref_accessmap_umlc_miss(uns8 proc, Addr line, Addr pc, uns32 history) { (void)pc;(void)history;observe(mlc_instances,proc,line,0); }
void pref_accessmap_umlc_hit(uns8 proc, Addr line, Addr pc, uns32 history) { (void)pc;(void)history;observe(mlc_instances,proc,line,1); }
void pref_accessmap_per_core_done(uns proc_id) {
  char name[80];snprintf(name,sizeof(name),"accessmap.%u.json",proc_id);
  FILE* out=fopen(name,"w");if (!out) return;
  fprintf(out,"{\"schema\":1,\"scope\":\"cumulative including warmup\",\"total_new_hardware_bytes\":%lu,\"instances\":[",(unsigned long)total_hardware_bytes);
  Am_Instance* levels[2]={dcache_instances,mlc_instances};int written=0;
  for (unsigned i=0;i<2;++i) if (levels[i]) {
    const Am_Counters* c=&levels[i][proc_id].state.counters;
    fprintf(out,"%s{\"training\":\"%s\",\"observations\":%llu,\"admitted\":%llu,\"repeats\":%llu,\"matches\":%llu,\"predictions\":%llu,\"enqueued\":%llu,\"queue_full\":%llu,\"duplicates\":%llu,\"boundary\":%llu}",written++?",":"",i?"MLC":"DCACHE",(unsigned long long)c->observations,(unsigned long long)c->admitted,(unsigned long long)c->repeats,(unsigned long long)c->matches,(unsigned long long)c->predictions,(unsigned long long)c->enqueued,(unsigned long long)c->queue_full,(unsigned long long)c->duplicates,(unsigned long long)c->boundary);
  }
  fprintf(out,"]}\n");fclose(out);
}
