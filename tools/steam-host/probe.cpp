// Reads the shape of Valve's client: no account, nothing sent.
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <typeinfo>
#include <unistd.h>
typedef void*(*CI)(const char*,int*);
static void*base;static void dump(const char*n,void*o,int count){if(!o){printf("%s null\n",n);return;}void**v=*(void***)o;printf("%s %s\n",n,((std::type_info*)v[-1])->name());for(int i=0;i<count;i++){Dl_info d;if(!dladdr(v[i],&d)||d.dli_fbase!=base)break;printf("%s[%d] %lx\n",n,i,(long)((char*)v[i]-(char*)base));}}
int main(int c,char**a){setvbuf(stdout,0,_IONBF,0);int run(char**);return run(a);}
int run(char**a){char p[600];snprintf(p,600,"%s/libsteamclient.so",a[1]);void*h=dlopen(p,RTLD_NOW);if(!h){puts(dlerror());return 1;}
 CI ci=(CI)dlsym(h,"CreateInterface");Dl_info d;dladdr((void*)ci,&d);base=d.dli_fbase;printf("CreateInterface %lx\n",(long)((char*)ci-(char*)base));
 int e=0;void*en=ci("CLIENTENGINE_INTERFACE_VERSION005",&e);dump("engine",en,70);
 int pipe=0;int user=((int(*)(int*))dlsym(h,"Steam_CreateGlobalUser"))(&pipe);printf("user %d pipe %d\n",user,pipe);if(!user)return 0;
 void*(**v)(void*,int,int)=*(void*(***)(void*,int,int))en;int which[]={8,13,17};const char*n[]={"user","friends","apps"};for(int i=0;i<3;i++)dump(n[i],v[which[i]](en,user,pipe),260);
 _exit(0);}
