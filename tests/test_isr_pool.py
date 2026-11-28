"""Exercise the pinned port's actual FromISR pool code with qf_mem.c.

Only critical-section boundaries are host stubs. This tests memory-pool API
interoperability; native IRQ scheduling is verified separately.
"""
from pathlib import Path
import subprocess
import sys
root = Path(__file__).resolve().parents[1]
port = Path(sys.argv[1]) if len(sys.argv)>1 else root / 'firmware/Middlewares/qpc/ports/freertos/qf_port.c'
source = port.read_text()
license_text = source[:source.index('#define QP_IMPL')]
isr_start = source.index('QEvt *QF_newXFromISR_(')
isr = source[isr_start:source.index('#endif // (QF_MAX_EPOOL > 0U)', isr_start)]
prefix = '''
#define QP_IMPL
#include "qp_port.h"
#include "qp_pkg.h"
#include "qsafe.h"
#include "qs_dummy.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned UBaseType_t;
#define portSET_INTERRUPT_MASK_FROM_ISR() 0U
#define portCLEAR_INTERRUPT_MASK_FROM_ISR(x) ((void)(x))
Q_DEFINE_THIS_MODULE("actual_freertos_isr_pool")
QF_Attr QF_priv_;
QEvt *QF_newXFromISR_(uint_fast16_t, uint_fast16_t, enum_t);
void *QMPool_getFromISR(QMPool *, uint_fast16_t, uint_fast8_t);
void QMPool_putFromISR(QMPool *, void *, uint_fast8_t);
void QF_gcFromISR(QEvt const *);
void QF_enterCriticalSection_(void) {}
void QF_leaveCriticalSection_(void) {}
void dw_pool_invalid(void *a,void *b,void *c,void *d,unsigned e) {(void)a;(void)b;(void)c;(void)d;(void)e;}
Q_NORETURN Q_onError(char const *module,int_t id) {fprintf(stderr,"Actual pool assertion %s:%d\\n",module,id);exit(3);}
'''
main = '''
static void use_block(void *block) {
    memset(block,0x65,10*sizeof(void *));
    /* A live event's header differs from its duplicate-link storage. */
    ((void **)block)[0]=(void *)0x1234;((void **)block)[1]=(void *)0;
}
typedef struct { QEvt super; uint32_t request; } Request;

static void one_block(int hard) {
    static QF_MPOOL_EL(Request) storage[1];
    QF_poolInit(storage,sizeof(storage),sizeof(Request));
    Request *held=Q_NEW(Request,Q_USER_SIG);
    assert(held);
    held->request=123;
    if(hard){
        Request *second=Q_NEW(Request,Q_USER_SIG);
        (void)second;
        assert(0 && "Q_NEW must assert on an exhausted one-block pool");
    }
    unsigned dropped=0;
    for(unsigned i=0;i<30;i++){
        QEvt *event=QF_newXFromISR_(sizeof(Request),0,Q_USER_SIG);
        if(!event)dropped++;
    }
    assert(dropped==30 && held->request==123);
    QF_gc(&held->super);
    QEvt *reused=QF_newXFromISR_(sizeof(Request),0,Q_USER_SIG);
    assert(reused==(QEvt *)held);
    QF_gcFromISR(reused);
    puts("QP one-block soft FromISR PASS: 30/30 drops, held event intact, block reused after release");
}

int main(int argc,char **argv) {
    if(argc==2){one_block(strcmp(argv[1],"hard")==0);return 0;}
    static void *storage[14*10]; QMPool pool;
    QMPool_init(&pool,storage,sizeof(storage),10*sizeof(void *));
    for(unsigned repeat=0;repeat<1000;repeat++){
        void *block=QMPool_get(&pool,0,0);assert(block);
        use_block(block);QMPool_putFromISR(&pool,block,0);
        block=QMPool_get(&pool,0,0);assert(block);
        use_block(block);QMPool_put(&pool,block,0);
        block=QMPool_getFromISR(&pool,0,0);assert(block);
        use_block(block);QMPool_put(&pool,block,0);
        block=QMPool_getFromISR(&pool,0,0);assert(block);
        use_block(block);QMPool_putFromISR(&pool,block,0);
        assert(pool.nFree==14);
    }
    void *used[14];for(unsigned i=0;i<14;i++){used[i]=QMPool_getFromISR(&pool,0,0);assert(used[i]);}
    assert(!QMPool_getFromISR(&pool,0,0));
    for(unsigned i=0;i<14;i++){use_block(used[i]);QMPool_put(&pool,used[i],0);}
    assert(pool.nFree==14&&pool.nMin==0);
    puts("Actual FreeRTOS/QP pool task-ISR interoperability PASS: 4000 mixed cycles,14-block exhaustion/recovery, duplicate-storage contracts enabled");
}
'''
out = root/'build-tests/isr_pool_port.c'
out.parent.mkdir(exist_ok=True)
out.write_text(license_text+prefix+isr+main)
subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror',
               '-Ifirmware/App','-Ifirmware/Middlewares/qpc/ports/posix-qv',
               '-Ifirmware/Middlewares/qpc/include',str(out),
               'firmware/Middlewares/qpc/src/qf/qf_mem.c','firmware/Middlewares/qpc/src/qf/qf_dyn.c',
               'firmware/Middlewares/qpc/src/qf/qf_act.c',
               '-o','build-tests/test_isr_pool'],cwd=root,check=True)
exe = str(root/'build-tests/test_isr_pool')
subprocess.run([exe],cwd=root,check=True)
hard = subprocess.run([exe,'hard'],cwd=root,capture_output=True,text=True)
assert hard.returncode == 3 and 'qf_dyn:630' in hard.stderr, hard.stderr
print('QP one-block hard Q_NEW PASS: expected', hard.stderr.strip(), flush=True)
subprocess.run([exe,'soft'],cwd=root,check=True)
