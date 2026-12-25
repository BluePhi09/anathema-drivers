#define RECEIVER
#import "share.h"
#include <spawn.h>
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
extern char **environ;
int main(void) {
    setvbuf(stdout,NULL,_IONBF,0);
    xpc_connection_t listener=xpc_connection_create_mach_service(SERVICE,NULL,XPC_CONNECTION_MACH_SERVICE_LISTENER);
    if(!listener) return 2;
    pid_t child;
    char *args[]={"./writer","g1",NULL};
    int err=posix_spawn(&child,args[0],NULL,NULL,args,environ);
    if(err) {printf("spawn error %d\n",err);return 3;}
    xpc_connection_set_event_handler(listener,^(xpc_object_t peer){
        if(xpc_get_type(peer)!=XPC_TYPE_CONNECTION) return;
        xpc_connection_t conn=(xpc_connection_t)peer;
        if(xpc_connection_get_pid(conn)!=child || xpc_connection_get_euid(conn)!=geteuid()){
            xpc_connection_cancel(conn);return;
        }
        xpc_connection_set_event_handler(conn,^(xpc_object_t event){
            if(xpc_get_type(event)!=XPC_TYPE_DICTIONARY) return;
            xpc_object_t reply=xpc_dictionary_create_reply(event);
            if(!reply) return;
            xpc_object_t value=xpc_dictionary_get_value(event,"surface");
            IOSurfaceRef s=value?IOSurfaceLookupFromXPCObject(value):NULL;
            if(s){
                xpc_dictionary_set_uint64(reply,"id",IOSurfaceGetID(s));
                xpc_dictionary_set_uint64(reply,"digest",digest(s));
                CFRelease(s);
            }
            xpc_dictionary_set_uint64(reply,"reader",getpid());
            xpc_connection_send_message(xpc_dictionary_get_remote_connection(event),reply);
        });
        xpc_connection_resume(conn);
    });
    xpc_connection_resume(listener);
    for(int i=0;i<90;i++) {
        int status=0;
        pid_t got=waitpid(child,&status,WNOHANG);
        if(got==child) return WIFEXITED(status)?WEXITSTATUS(status):4;
        if(got<0 && errno!=EINTR) return 5;
        sleep(1);
    }
    puts("FAIL writer timeout");
    kill(child,SIGKILL);
    waitpid(child,NULL,0);
    return 6;
}
