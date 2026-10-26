#include <jni.h>
#include <node.h>
#include <unistd.h>
#include <cstdlib>
#include <signal.h>
#include <string>
#include <vector>

extern "C" JNIEXPORT void JNICALL
Java_stsync_android_EmbeddedNode_requestStop(JNIEnv*, jobject) {
    kill(getpid(), SIGTERM);
}

extern "C" JNIEXPORT jint JNICALL
Java_stsync_android_EmbeddedNode_run(JNIEnv* env, jobject, jstring root, jstring script) {
    const char* directory = env->GetStringUTFChars(root, nullptr);
    std::string working(directory);
    env->ReleaseStringUTFChars(root, directory);
    const char* source = env->GetStringUTFChars(script, nullptr);
    std::string entry(source);
    env->ReleaseStringUTFChars(script, source);
    if (chdir(working.c_str()) != 0) return -1;
    setenv("HOME", working.c_str(), 1);
    setenv("TMPDIR", working.c_str(), 1);
    setenv("STSYNC_NODE_ENTRY", entry.c_str(), 1);
    const std::vector<std::string> arguments{"node", "require(process.env.STSYNC_NODE_ENTRY)"};
    const auto initialization = node::InitializeOncePerProcess(arguments);
    if (initialization->early_return()) return initialization->exit_code();

    std::vector<std::string> errors;
    const auto environment_flags = static_cast<node::EnvironmentFlags::Flags>(
        node::EnvironmentFlags::kDefaultFlags & ~node::EnvironmentFlags::kOwnsProcessState);
    auto setup = node::CommonEnvironmentSetup::Create(
        initialization->platform(), &errors, initialization->args(),
        initialization->exec_args(), environment_flags);
    if (!setup) {
        node::TearDownOncePerProcess();
        return 1;
    }

    int exit_code = 1;
    {
        v8::Locker locker(setup->isolate());
        v8::Isolate::Scope isolate_scope(setup->isolate());
        v8::HandleScope handle_scope(setup->isolate());
        v8::Context::Scope context_scope(setup->context());
        if (!node::LoadEnvironment(
                 setup->env(),
                 "const publicRequire = require('node:module').createRequire(process.cwd() + '/');"
                 "globalThis.require = publicRequire;"
                 "require('node:vm').runInThisContext(process.argv[1]);")
                 .IsEmpty()) {
            exit_code = node::SpinEventLoop(setup->env()).FromMaybe(1);
            node::Stop(setup->env());
        }
    }
    setup.reset();
    node::TearDownOncePerProcess();
    return exit_code;
}
