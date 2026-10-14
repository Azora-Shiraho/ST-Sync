package stsync.bridge;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;

// Loads the JNI library for the JVM verification program.
//
// The repository path contains non-ASCII characters. System.load may therefore
// fail depending on the platform encoding the JVM uses for native paths, so the
// loader tries the path as given first and falls back to a copy under an ASCII
// temporary directory. The verification log records which one was used.
final class NativeLoader {

    private NativeLoader() {
    }

    static Path load(Path library) throws IOException {
        final Path absolute = library.toAbsolutePath().normalize();
        if (!Files.isRegularFile(absolute)) {
            throw new IOException("native library not found: " + absolute);
        }
        try {
            System.load(absolute.toString());
            System.out.println("native library: " + absolute + " (loaded in place)");
            return absolute;
        } catch (UnsatisfiedLinkError | SecurityException error) {
            System.out.println("native library: direct load failed ("
                    + error.getClass().getSimpleName()
                    + "); retrying from an ASCII temporary directory");
        }
        final Path directory = Files.createTempDirectory("stsync-jni-");
        final Path copy = directory.resolve(absolute.getFileName().toString());
        Files.copy(absolute, copy, StandardCopyOption.REPLACE_EXISTING);
        System.load(copy.toString());
        System.out.println("native library: " + copy + " (temporary copy)");
        return copy;
    }
}