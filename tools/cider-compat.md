# Checking a Cider PluginKit plugin

Run the checker from a trusted Pear Music checkout with Node.js 22.13
or newer. It needs no npm packages, Cider installation, Apple account or
network access. Use the plugin’s unbundled source directory when possible.

```sh
node tools/cider-compat.mjs examples/cider
node tools/cider-compat.mjs /path/to/my-plugin/src
node tools/cider-compat.mjs --json /path/to/my-plugin/src/main.ts
node tools/cider-compat.mjs --sdk /path/to/PluginKit
node --test tests/cider-compat.test.mjs
```

The text report groups distinct references and shows one source file for
each. JSON lists all matching files. Treat findings as leads for testing.

| Result | Meaning |
| --- | --- |
| exposed | The bridge exposes the name, or the probe observed the event. |
| limited | A renderer or API exists with differences such as opt-in controls, approval prompts or a simulated audio graph. |
| gap | The fixture lacks the member, the method throws an unavailable error, or code appears to require an offline restriction to be lifted. Check for optional fallbacks. |
| review | The scanner needs help resolving the reference or the probe did not observe an event. |

With `--strict`, gaps, review items or an empty report return exit code 1.
Usage and read errors return 2. A successful scan cannot establish
compatibility, safety, correct UI rendering or working audio. Verify needed
features in Pear’s isolated plugin worker with the intended permissions.
A single feature can appear under multiple names, such as a Vue tag and
a renderer. Avoid interpreting counts as a percentage of working plugins.

## Reproducing the SDK comparison

The reference sources used to develop this checker were [PluginKit
1.0.1](https://github.com/ciderapp/PluginKit/tree/bff8733dd59a1fd5e2ab172c13f87670b308cfae)
and the [Cider plugin template](https://github.com/ciderapp/plugin-template/tree/01129d6bacc3a4ee4fc44a71b62fc54fadcd5acb).
For comparison across revisions, keep both checkouts at the same commits
and record the Pear revision and Node version alongside the reports.
Run `--sdk` against the PluginKit source tree and the regular scan against
the template’s `src` folder. The SDK scan reads runtime re-exports from
`src/index.ts`, AppleMusic static members, dialog and context menu declarations,
PAPI events, component names and custom tags. It omits type-only exports and
separate entry points such as mDNS. It does not inspect every property of
Cider’s internal stores.

The probe loads only this checkout’s `src/Cider/host.js` with an in-memory
DOM and a fixed synthetic registration in place of its dynamic import.
It observes registration, page navigation, immersive and miniplayer changes,
and synthetic playback updates. Node’s VM is a test double. The checker
never sends scanned code to it, imports plugin modules, runs a build,
executes package scripts, or follows project imports.

## Limits of source inspection

The scanner checks JS, TS and Vue source, skipping hidden folders,
`node_modules`, `coverage`, `vendor` and symlinks. The plugin scan ignores
declaration, `.test` and `.spec` files. Limits are 4 MiB per file, 32 MiB
total, 20,000 directory entries and 32 levels. Extract any source archive
separately before scanning.

It recognizes common named and namespace imports, simple aliases, literal
events, host object paths, Vue tags and selected browser dependencies.
TypeScript stripping uses Node’s built-in parser where available. Some
Node releases print an experimental warning on stderr. If stripping fails,
the report marks that file for review and scans its tokens. Conditional
branches, regular expressions, scoped or shadowed names, wrappers, bundled
SDK code, template expressions, dynamic keys and minification can produce
false positives or missed references. Review external requests and
permission requirements separately.

## Checking real plugin startup

For built ZIP packages you trust, use the optional [plugin runtime](../README.md#cider-plugins)
and a fresh virtual X display. This separate test runs plugin code in
Pear’s isolated WebKitGTK worker. It sends a synthetic catalog song
and no playback, catalog, spectrum or library permissions. The normal
test suite never discovers or executes user packages.

```sh
dbus-run-session -- xvfb-run -a dotnet run -c Release --project tests/Tests.csproj -- \
    --check-cider /path/to/first.zip /path/to/second.zip
```

The test expects a ready message with commands within 20 seconds for each
package. A plugin that only provides an effect or background service might
legitimately register none. The test does not use the commands or establish
whether any online service, effect, setting or layout works.

In a Linux test against the Cider 4.0.17 host interface, the checker found
29 of 29 top-level runtime exports in PluginKit 1.0.1, 58 of 59 named
components and 101 of 114 declared tags. The missing component is
`HLSVideo`. Missing tags include the full app shell, playlist editor,
station creation and 3D queue. The main app plays Apple music videos
separately. Plugins have no direct network, Node.js or Electron access.
