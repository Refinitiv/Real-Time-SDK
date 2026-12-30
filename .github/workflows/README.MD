# Luxonit builds of the Java RTSDK

| Workflow | Runs on | Publishes |
| --- | --- | --- |
| `gradle.yml` (Java CI) | push to any branch, pull request to `master` | snapshot, for example `3.10.1.0-my-branch-SNAPSHOT` |
| `release.yml` (Java Release) | published GitHub release with a `v*` tag | release, for example tag `v1.0.0` gives `1.0.0` |
| `changelog.yml` | merge to `master`, published release | pull request that updates `CHANGELOG.md` |
| `java-test.yml` | called by the first two | test reports |

The snapshot version starts with `ext.SpecificationVersion` from `Java/build.gradle`.
All Luxonit build logic is in `Java/gradle/luxonit.gradle`, which `Java/build.gradle` applies with one line.

## Branches and versions

`master` is an upstream release plus the Luxonit commits. The tag `v0.0.0` marks the upstream commit it started from,
`Real-Time-SDK-2.4.1.L1`, and the changelog starts there.

Luxonit releases have their own version numbers, starting with `v1.0.0`. The jar manifests keep the upstream version,
for example `3.10.1.0`, which is also what the SDK reports at runtime.

To take over a new upstream release, merge its tag, for example `git merge Real-Time-SDK-2.4.1.L2`.
Do not use **Sync fork** on GitHub: it merges whatever is on the upstream `master`, released or not.

## Secrets

The names are the same as in our fastutil fork.

| Secret | Value |
| --- | --- |
| `MAVEN_GROUP_ID` | required, `com.luxonit.refinitiv` |
| `MAVEN_SNAPSHOTS_REPOSITORY_URL` | optional, default is GitHub Packages of this repository |
| `MAVEN_STAGING_REPOSITORY_URL` | optional, default is GitHub Packages of this repository |

`MAVEN_GROUP_ID` replaces `com.refinitiv` in the upstream group ids, so `com.refinitiv.ema:ema` becomes
`com.luxonit.refinitiv.ema:ema`. The Java packages do not change. Maven and Gradle do not see the two as the same
library, so exclude `com.refinitiv.*` in a project that also gets the upstream jars through another dependency.

GitHub Packages accepts only lowercase artifact ids, so three of them differ from upstream: `etavalueadd`,
`etavalueaddcache` and `etajconverter`.

The workflows log in to the repository with the `GITHUB_TOKEN` of the run. That token can only publish to the
GitHub Packages of this repository, so the URLs must not point to the packages of another one.

## Tests

The suites take about two hours in a row and share fixed TCP ports. `java-test.yml` therefore splits them into parts
with a runner each, the longest takes about half an hour. Some network tests are timing-sensitive, so a failed test runs
up to two more times. A failed EMA test can leave its server open, and then the rest of its class fails with
`Address already in use`. The retry runs in a new JVM, where the ports are free again. More than 30 failures in a part
are not retried.

`JsonRealConverterTest` fails on a machine with a decimal comma. Add `"-PvmArgs=-Duser.language=en"` there.

## Local build

```
cd Java
./gradlew luxonitDist -PprojectVersion=1.0.0
```

The jars and POMs are in `Java/build/luxonit-dist`. The first build downloads the RTSDK-BinaryPack from the
upstream release. It has its own LSEG license, so the workflows do not publish anything from it.
