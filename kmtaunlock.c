#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <dlfcn.h>
struct QSEECom_handle; typedef struct QSEECom_handle QSEECom_handle;
typedef int (*fn_start_app_t)(QSEECom_handle **handle, const char *path, const char *app_name, uint32_t shared_buf_size);
typedef int (*fn_shutdown_app_t)(QSEECom_handle **handle);
typedef int (*fn_send_modified_cmd_t)(QSEECom_handle *handle, void *send_buf, uint32_t sbuf_len, void *resp_buf, uint32_t rbuf_len, void *ifd_data);
static fn_start_app_t g_start_app;
static fn_shutdown_app_t g_shutdown_app;
static fn_send_modified_cmd_t g_send_modified_cmd;

static int load_qseecom_handle(const char *libpath, const char *what) {
    void *h = dlopen(libpath, RTLD_NOW|RTLD_GLOBAL);
    if (!h) {
        const char *e = dlerror();
        printf("dlopen %s failed: %s\n",libpath,e?e:"(null)"); fflush(stdout);
        return -1;
    }
    g_start_app = (fn_start_app_t)dlsym(h,"QSEECom_start_app");
    g_shutdown_app = (fn_shutdown_app_t)dlsym(h,"QSEECom_shutdown_app");
    g_send_modified_cmd = (fn_send_modified_cmd_t)dlsym(h,"QSEECom_send_modified_cmd");
    if (!g_start_app || !g_shutdown_app || !g_send_modified_cmd) {
        printf("dlsym QSEECom symbols failed (%s): %s\n",libpath,dlerror()); fflush(stdout);
        return -1;
    }
    printf("libQSEEComAPI=%s\n",what); fflush(stdout);
    return 0;
}

static int init_qseecom(void) {
    /* 使用设备自带的 libQSEEComAPI.so（及其 /vendor/lib64 依赖，与该机 TEE/驱动版本匹配） */
    const char *sys[] = {"libQSEEComAPI.so", "/vendor/lib64/libQSEEComAPI.so", "/system/lib64/libQSEEComAPI.so"};
    for (int i=0;i<3;i++) {
        if (load_qseecom_handle(sys[i], sys[i]) == 0) return 0;
    }
    fprintf(stderr,"load QSEECom libs failed\n");
    return -1;
}
#define KEYMASTER_GET_VERSION 0x200U
#define KEYMASTER_READ_KM_DEVICE_STATE 0x202U
#define KEYMASTER_WRITE_KM_DEVICE_STATE 0x203U
#define DEVICE_MAGIC "ANDROID-BOOT!"
#define DEVICE_MAGIC_SIZE 13
#define DATA_SIZE 8192U
typedef struct { uint32_t cmd_id; uint32_t shared_buf_ptr; uint32_t buf_size; } __attribute__((packed)) km_rw_req_t;
typedef struct { uint32_t cmd_id; uint64_t shared_buf_ptr; uint32_t buf_size; } __attribute__((packed)) km_rw_req64_t;
_Static_assert(sizeof(km_rw_req64_t)==16,"req64 size");
typedef struct { int32_t status; uint32_t unknown; int32_t rsp_status; } __attribute__((packed)) km_rw_rsp_t;
typedef struct { uint32_t cmd_id; } __attribute__((packed)) km_ver_req_t;
typedef struct { int32_t status; uint32_t major, minor, app_major, app_minor; } __attribute__((packed)) km_ver_rsp_t;
typedef struct { int32_t fd; uint32_t cmd_buf_offset; } ion_fd_entry_t;
typedef struct { ion_fd_entry_t data[4]; } ion_fd_info_t;
#define DMA_HEAP_IOC_MAGIC 'H'
#define DMA_HEAP_IOCTL_ALLOC _IOWR(DMA_HEAP_IOC_MAGIC, 0x0, struct dma_heap_allocation_data)
struct dma_heap_allocation_data { uint64_t len; uint32_t fd; uint32_t fd_flags; uint64_t heap_flags; };
static const char *DMA_HEAPS[] = { "/dev/dma_heap/qcom,qseecom", "/dev/dma_heap/qcom,qseecom-ta" };
static int alloc_dma(void **out, int *outfd, size_t sz, int *heap_idx) {
    for (int i=0;i<2;i++) {
        if (heap_idx && *heap_idx>=0 && i!=*heap_idx) continue;
        int hfd=open(DMA_HEAPS[i],O_RDONLY|O_CLOEXEC); if(hfd<0) continue;
        struct dma_heap_allocation_data a; memset(&a,0,sizeof(a)); a.len=sz; a.fd_flags=O_RDWR|O_CLOEXEC;
        if(ioctl(hfd,DMA_HEAP_IOCTL_ALLOC,&a)<0){ close(hfd); continue; }
        void *m=mmap(NULL,sz,PROT_READ|PROT_WRITE,MAP_SHARED,(int)a.fd,0); close(hfd);
        if(m==MAP_FAILED){ close((int)a.fd); continue; }
        memset(m,0,sz); *out=m; *outfd=(int)a.fd; if(heap_idx) *heap_idx=i; printf("dma heap=%s virt=%p fd=%d\n",DMA_HEAPS[i],m,(int)a.fd); return 0;
    }
    return -1;
}
int main(int argc,char **argv){
    /* 用法: kmtaunlock [probe|unlock|lock]，默认 probe（只读探测）
       unlock: unlock=1, unlock_critical=1
       lock:   unlock=0, unlock_critical=0 */
    const char *mode = (argc>1)?argv[1]:"probe";
    int do_write=0, unlock_val=0;
    if(strcmp(mode,"probe")==0){ do_write=0; }
    else if(strcmp(mode,"unlock")==0){ do_write=1; unlock_val=1; }
    else if(strcmp(mode,"lock")==0){ do_write=1; unlock_val=0; }
    else { printf("usage: %s [probe|unlock|lock]\n",argv[0]); return 1; }
    printf("mode=%s\n",mode); fflush(stdout);
    if(init_qseecom()!=0) return 3;
    int rc=0;
    void *data=NULL; int dfd=-1; int heap_idx=-1;
    if(alloc_dma(&data,&dfd,DATA_SIZE,&heap_idx)<0){ printf("dma alloc failed errno=%d\n",errno); return 2; }
    struct {const char *path; const char *name;} apps[]={
        {"/vendor/lib64/","keymaster64"},
        {"/vendor/lib64/","keymaster"},
        {"/vendor/firmware/keymaster","keymaster"},
        {"/vendor/firmware/keymaster","keymaster64"},
        {"/vendor/firmware/","keymaster"},
        {"/vendor/","keymaster"},
    };
    for(unsigned ai=0; ai<sizeof(apps)/sizeof(apps[0]); ai++){
        QSEECom_handle *h=NULL; int r=g_start_app(&h,apps[ai].path,apps[ai].name,0x4000);
        printf("start_app(path=%s,name=%s) rc=%d handle=%p\n",apps[ai].path,apps[ai].name,r,(void*)h); fflush(stdout);
        if(r!=0||!h) continue;
        { km_ver_req_t req; km_ver_rsp_t rsp; ion_fd_info_t ifd; memset(&req,0,sizeof(req)); memset(&rsp,0,sizeof(rsp)); memset(&ifd,0,sizeof(ifd)); req.cmd_id=KEYMASTER_GET_VERSION; r=g_send_modified_cmd(h,&req,sizeof(req),&rsp,sizeof(rsp),&ifd); printf("  GET_VERSION rc=%d status=%d ver=%u.%u app=%u.%u\n",r,rsp.status,rsp.major,rsp.minor,rsp.app_major,rsp.app_minor); fflush(stdout); if(r!=0||rsp.status!=0){ g_shutdown_app(&h); continue; } }
        unsigned sizes[2]={8192U,4096U}; int got=0;
        for(int si=0;si<2;si++){
            km_rw_req64_t req; km_rw_rsp_t rsp; ion_fd_info_t ifd; memset(&req,0,sizeof(req)); memset(&rsp,0,sizeof(rsp)); memset(&ifd,0,sizeof(ifd)); memset(data,0,DATA_SIZE);
            req.cmd_id=KEYMASTER_READ_KM_DEVICE_STATE; req.shared_buf_ptr=0; req.buf_size=sizes[si]; ifd.data[0].fd=dfd; ifd.data[0].cmd_buf_offset=4;
            r=g_send_modified_cmd(h,&req,sizeof(req),&rsp,sizeof(rsp),&ifd); unsigned char *rb=(unsigned char*)&rsp;
            printf("  READ(buf=%u) rc=%d status=%d rsp_status=%d raw=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x\n",sizes[si],r,rsp.status,rsp.rsp_status,rb[0],rb[1],rb[2],rb[3],rb[4],rb[5],rb[6],rb[7],rb[8],rb[9],rb[10],rb[11]); fflush(stdout);
            if(r==0&&rsp.status==0&&rsp.rsp_status==0){
                unsigned char *p=(unsigned char*)data; int off=-1; for(unsigned i=0;i+0xca8<=DATA_SIZE;i+=4){ if(memcmp(p+i,DEVICE_MAGIC,DEVICE_MAGIC_SIZE)==0){ off=(int)i; break; } }
                printf("  DeviceInfo off=%d magic=%.13s unlock=%u critical=%u charger=%u verity=%u\n",off,off>=0?(char*)(p+off):"",off>=0?p[off+13]:0,off>=0?p[off+14]:0,off>=0?p[off+15]:0,off>=0?p[off+0xA5]:0); fflush(stdout);
                if(off>=0 && do_write){
                    p[off+13]=(unsigned char)unlock_val; p[off+14]=(unsigned char)unlock_val;
                    memset(&req,0,sizeof(req)); memset(&rsp,0,sizeof(rsp)); memset(&ifd,0,sizeof(ifd)); req.cmd_id=KEYMASTER_WRITE_KM_DEVICE_STATE; req.shared_buf_ptr=0; req.buf_size=sizes[si]; ifd.data[0].fd=dfd; ifd.data[0].cmd_buf_offset=4;
                    r=g_send_modified_cmd(h,&req,sizeof(req),&rsp,sizeof(rsp),&ifd);
                    printf("  WRITE(%s) rc=%d status=%d rsp_status=%d\n",unlock_val?"unlock":"lock",r,rsp.status,rsp.rsp_status); fflush(stdout);
                }
                got=1; break;
            }
        }
        if(got && do_write) { g_shutdown_app(&h); rc=0; break; }
        g_shutdown_app(&h);
    }
    if(data) munmap(data,DATA_SIZE); if(dfd>=0) close(dfd);
    return rc;
}