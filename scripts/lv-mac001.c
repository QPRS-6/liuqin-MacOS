#ifdef PROBE_LIBRARY
int mac001_probe_value(void) { return 5717; }
#else
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/sysctl.h>
extern int csops(pid_t, unsigned, void *, size_t);
int main(void) {
    char build[64]="unknown", arch[64]="unknown";
    size_t len=sizeof build;
    sysctlbyname("kern.osversion",build,&len,NULL,0);
    len=sizeof arch;
    sysctlbyname("hw.machine",arch,&len,NULL,0);
    uint32_t flags=0;
    setbuf(stdout,NULL);
    printf("%s build=%s machine=%s pid=%d\n",PROBE_NAME,build,arch,getpid());
    if (csops(getpid(),0,&flags,sizeof flags)) perror("csops");
    else printf("flags=%#x require_lv=%d forced_lv=%d\n",flags,!!(flags&0x2000),!!(flags&0x10));
    void *h=dlopen("@executable_path/../Frameworks/libProbe.dylib",RTLD_NOW|RTLD_LOCAL);
    if (!h) { fprintf(stderr,"dlopen: %s\n",dlerror()); return 1; }
    int (*value)(void)=dlsym(h,"mac001_probe_value");
    int ok=value && value()==5717;
    printf("library=%s\n",ok?"PASS":"FAIL");
    dlclose(h);
    return !ok;
}
#endif
