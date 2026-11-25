# Android SillyTavern 1.19.1 runtime overlay

This Android-only manifest retains 47 original patches and replaces only the affected authorization-core-storage patch. Desktop qualification and its existing baseline stay unchanged. Do not promote continuity capabilities based on this Android runtime overlay.

The generated source archive contains the complete effective patch set, original upstream file inputs and matching baseline. In the extracted source archive, run `python prepare_candidate.py --source-tree upstream --output-tree <new-sibling-directory>` with GNU patch. The recorded path set and digests are strict; a line offset under zero fuzz is not a content substitution. The full upstream 1.19.1 tree and its unmodified files are packed separately in the bundled runtime.
