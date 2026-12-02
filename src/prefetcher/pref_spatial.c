/* Online bounded spatial footprints through existing HWP callbacks only. */
#include "prefetcher/pref_spatial.h"
#include "prefetcher/pref_spatial.param.h"
#include "prefetcher/spatial_core.h"
#include "globals/assert.h"
#include "globals/global_defs.h"
#include "globals/global_vars.h"
#include "globals/utils.h"
#include "core.param.h"
#include "memory/memory.param.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { Spatial_State state;HWP_Info* info;HWP_Type destination;uns8 proc; } Spatial_Instance;
static Spatial_Instance* dc_instances;
static Spatial_Instance* mlc_instances;
static size_t new_hardware_bytes;
static int issue(void* opaque,uint64_t line) {
  Spatial_Instance* i=(Spatial_Instance*)opaque;
  return pref_addto_dest_req_queue(i->proc,i->destination,(Addr)line,i->info->id);
}
static void observe(Spatial_Instance* instances,uns8 proc,Addr line,Addr pc,int hit) {
  if(!instances || !pc || pc==(Addr)-1)return;
  spatial_observe(&instances[proc].state,(uint64_t)(line>>LOG2(DCACHE_LINE_SIZE)),
    (uint64_t)pc,hit,issue,&instances[proc]);
}
static Spatial_Instance* create(HWP* hwp,Pref_Train_Level level,const Spatial_Config* c) {
  Spatial_Instance* p=(Spatial_Instance*)calloc(NUM_CORES,sizeof(*p));
  ASSERTM(0,p!=NULL,"SPATIAL allocation failed\n");
  for(uns i=0;i<NUM_CORES;++i) {
    int ok=spatial_init(&p[i].state,c);ASSERTU(i,ok);
    p[i].info=hwp->hwp_info;p[i].proc=(uns8)i;p[i].destination=pref_hwp_instance_dest(hwp,level);
  }
  return p;
}
void pref_spatial_init(HWP* hwp) {
  if(!pref_hwp_enabled(hwp))return;
  Spatial_Config c={PREF_SPATIAL_ACTIVE_ENTRIES,PREF_SPATIAL_HISTORY_ENTRIES,
    PREF_SPATIAL_REGION_LINES,PREF_SPATIAL_DEGREE,PREF_SPATIAL_THRESHOLD,
    PREF_SPATIAL_ROTATE,PREF_SPATIAL_GENERATION_WINDOW,PREF_SPATIAL_PRESSURE_GATE,
    PREF_SPATIAL_HISTORY_WAYS};
  ASSERTM(0,DCACHE_LINE_SIZE==64,"SPATIAL requires64B Golden Cove lines\n");
  ASSERTM(0,c.history_ways==2 || c.history_ways==4,"SPATIAL history ways must be 2 or 4\n");
  ASSERTM(0,spatial_config_valid(&c),"SPATIAL configuration out of range\n");
  ASSERTM(0,!pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UL1),"SPATIAL trains DCACHE/MLC only\n");
  uns n=pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_DCACHE)+pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UMLC);
  new_hardware_bytes=spatial_hardware_bytes(&c)*n*NUM_CORES;
  /* Candidate cap is not a whole-configuration budget proof; runner audits totals. */
  ASSERTM(0,new_hardware_bytes<=96*1024,"SPATIAL new state exceeds96KiB\n");
  if(pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_DCACHE))dc_instances=create(hwp,PREF_TRAIN_LEVEL_DCACHE,&c);
  if(pref_hwp_instance_enabled(hwp,PREF_TRAIN_LEVEL_UMLC))mlc_instances=create(hwp,PREF_TRAIN_LEVEL_UMLC,&c);
  hwp->hwp_info->enabled=TRUE;
}
void pref_spatial_dl0_miss(Addr line,Addr pc){observe(dc_instances,0,line,pc,0);}
void pref_spatial_dl0_hit(Addr line,Addr pc){observe(dc_instances,0,line,pc,1);}
void pref_spatial_umlc_miss(uns8 proc,Addr line,Addr pc,uns32 history){(void)history;observe(mlc_instances,proc,line,pc,0);}
void pref_spatial_umlc_hit(uns8 proc,Addr line,Addr pc,uns32 history){(void)history;observe(mlc_instances,proc,line,pc,1);}
void pref_spatial_per_core_done(uns proc) {
  char name[80];snprintf(name,sizeof(name),"spatial.%u.json",proc);FILE* out=fopen(name,"w");if(!out)return;
  fprintf(out,"{\"schema\":1,\"scope\":\"cumulative including warmup\",\"total_new_hardware_bytes\":%lu,\"instances\":[",(unsigned long)new_hardware_bytes);
  Spatial_Instance* levels[2]={dc_instances,mlc_instances};unsigned written=0;
  for(unsigned j=0;j<2;++j)if(levels[j]) {
    Spatial_State* s=&levels[j][proc].state;Spatial_Counters* c=&s->counters;
    fprintf(out,"%s{\"training\":\"%s\",\"observations\":%llu,\"generations\":%llu,\"learned\":%llu,\"history_hits\":%llu,\"predictions\":%llu,\"enqueued\":%llu,\"queue_full\":%llu,\"timeout\":%llu",
      written++?",":"",j?"MLC":"DCACHE",(unsigned long long)c->observations,
      (unsigned long long)c->generations,(unsigned long long)c->learned,(unsigned long long)c->history_hits,
      (unsigned long long)c->predictions,(unsigned long long)c->enqueued,(unsigned long long)c->queue_full,(unsigned long long)c->timeout);
    if(s->config.pressure_gate) {
      fprintf(out,",\"pressure_gate\":%" PRIu32 ",\"gate_windows\":%" PRIu64
        ",\"gate_throttled_windows\":%" PRIu64 ",\"gate_suppressed\":%" PRIu64 ",\"gate_probes\":%" PRIu64,
        s->config.pressure_gate,c->gate_windows,c->gate_throttled_windows,c->gate_suppressed,c->gate_probes);
    }
    fputc('}',out);
  }
  fprintf(out,"]}\n");fclose(out);
}
