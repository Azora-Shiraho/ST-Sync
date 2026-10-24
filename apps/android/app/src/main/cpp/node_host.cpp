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
    std::vector<std::string> arguments{"node", entry};
    std::vector<char*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    return node::Start(static_cast<int>(argv.size()), argv.data());
}
