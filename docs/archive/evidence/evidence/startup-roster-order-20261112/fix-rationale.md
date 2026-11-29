# Fixed startup listener order, 23-patch diagnostic candidate

The v3 phone accepted the fixed 22-patch runtime but failed closed with `core-profile-roster-mismatch:message_received`. No generation/edit/save acceptance was recorded.

The pinned application's real path is `firstLoadInit` -> awaited `getSettings` -> `changeMainAPI` -> `setupChatCompletionPromptManager` -> `PromptManager.init`, followed later by `firstLoadInit` -> `initReasoning` -> `registerReasoningAppEvents`. Thus message_received registration is PromptManager then reasoning, not the reverse assumed by the candidate profile and its earlier test fixtures.

The new tail patch pins exactly that real order. It does not reorder actual upstream startup, sort or relax callback matching, invent bindings, or change user preferences. The other two multi-listener events were checked: message_edited is PromptManager then logprobs; legacy generation_started is macros then stateMacros, while the experimental mode has only stateMacros. All registered callbacks must still be exact module-owned identities, with fixed 9/10 counts according to actual initialized macro mode.

New VM tests execute the real complete startup-chain function bodies using explicit HTTP, DOM, and unrelated initializer adapters, and real listener registration. They reject reversed real callback order. These are not browser or phone acceptance tests.

The prior QA signing key was lost with the cloud snapshot. The replacement uses a new isolated application ID stsync.android.privateqa20261113 and a new debug key, without uninstalling or modifying the prior QA or production application. VersionCode is 4. Device validation remains pending until separately reported.

All production and full-application gates remain false. Seed23 contains exactly 25191 fixed manifest paths, 397929502 bytes, and no user data.
