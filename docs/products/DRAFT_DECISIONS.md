# QASSIMZ Draft: the Phase 0 decisions

Decided 2026-12-12. Owner: Ahmed Mahrous. Revised 2026-12-12 after his correction of the split. This is a record of decisions taken: not a normative rule, and not a proposal.

**Approved by him on 12 Dec 2026 at 23:38, with two amendments, both in the catalog and updates section:** D5's background download becomes optional and pauses itself during a render or an edit, and D1 drops public GitHub Releases altogether in favour of the static host. The seven below stand as approved with those two edits. Nothing else changed between the revision he read and this file.

Seven of the ten decisions at the end of the Draft build plan are decided here. Three are his and are recorded open at the end of this file: identity and icons, Draft's own look, and the shape of the library, which he took back as a UX decision when he corrected this draft.

His four red lines, recorded as he stated them and not reinterpreted:

- **macOS:** entirely out of v1 scope. Windows only, as already agreed.
- **Accounts:** no accounts and no sign-in in v1. The app is fully local and offline-first.
- **Code signing:** deferred until just before public shipping, with no paid certificate now.
- **Catalog and update location:** a zero-cost solution - static files, or local, or GitHub Releases later - with no backend server built in v1.

How to read it: each decision is dated, gives one line of reasoning, and says what it forecloses where that matters. Where a decision meets something he already said, his words are quoted with their date and the decision follows them. The eight technical decisions were delegated to Instinct on 12 Dec 2026 at 23:20, when he answered "اه تمام". At 23:26 the same night he set the red lines above and took one of the eight back, the shape of the library, which leaves seven decided here and three open. He approved those seven at 23:38 with the two amendments recorded at the top.

Nothing in this file starts an app or touches the engine. His rule stands: the engine closes before any app starts. This file exists so the decisions stop being a conversation that has to happen later.

## D1. The catalog and the updates are a signed static file; v1 has no backend

**Decided 2026-12-12. Rewritten the same night to his zero-cost red line.**

The catalog is one JSON document, signed with the same Ed25519 keys that sign update manifests. Draft fetches it over HTTPS from static hosting and refuses an unsigned or badly signed copy. The installer carries a copy of the catalog from its own build, so a first launch with no network still has something to show.

There is no backend in v1. No API, no endpoint that answers questions, no process of ours running anywhere to serve a catalog or a download. Everything is a plain file fetched over HTTPS.

The concrete zero-cost route:

- **Packages:** static files on the subdomain already planned for the download library (`draft.qassimz.com`, 9 Dec 2026), which is where Draft's real distribution happens, from the point the repo is locked before shipping. Nothing of Draft's goes on public GitHub at any stage, including while the engine repo is temporarily public during E0–E5: internal experiments and test builds stay in Actions Artifacts, which are outputs of a workflow rather than a distribution channel.
- **The catalog:** a `catalog.json` published as a static file on that host beside the packages, signed with the keys we hold.
- **A local copy:** the catalog shipped inside the installer build, used on first launch and whenever the network is not there.

Actions Artifacts are not a private channel while the repository is public. Any signed-in GitHub user with read access to a public repository can download its workflow artifacts - GitHub's own documentation says so: "People who are signed into GitHub and have read access to a repository can download workflow artifacts" (`https://docs.github.com/en/actions/how-tos/manage-workflow-runs/download-workflow-artifacts`, read 13 Dec 2026). So "keep it in Actions Artifacts" is a distribution statement, not a privacy one: during E0-E5, while `qassimz-core` is public, an artifact is downloadable by anyone with a GitHub account. Anything that has to stay private needs a private repository or an approved private delivery path rather than an artifact. Public engine CI logs are a different thing from downloadable packages, and neither is a distribution channel for Draft.

What a static route costs, stated plainly: no revocation and no dynamic gating. There is no list we can publish to switch an installed version off, no staged rollout, no kill switch, and no per-user or per-machine gating. A bad release is fixed by publishing a new one: the catalog is corrected, the bad package is delisted, and every install picks that up on its next check. A copy that already downloaded the bad package keeps it until it updates again.

A server is a later decision, not a v1 requirement. If updates ever need revocation, staged rollout or gating, that is the moment a backend becomes a decision, and it is not taken here.

What still holds from the first draft: a signed catalog is free, the keys are ours, and the packages are his.

Reasoning: he set the constraint himself on 12 Dec 2026 at 23:26 ("لازم يكون حل صفر تكلفة (ملفات Static / محلي أو Releases لاحقاً) بدون بناء سيرفر Backend في v1"), and at 23:38 he ruled out public GitHub releases as a distribution route even while the repo is public. The repo goes private before shipping anyway (12 Dec 2026, 03:58), so a runtime fetch from the repository was never going to survive to v1. A signed static file carries the same proof of origin as a served feed, minus revocation.

Forecloses: a v1 backend, revocation, staged rollout and gating, and public GitHub as a distribution channel at any point. Also forecloses a catalog edited without the signing key, including by us in a hurry.

His earlier words, unchanged: the GitHub repo stays his for editing and pushing updates, and the programs ship through the app and the website (5 Dec 2026, 18:00–18:04).

Consequence for names: catalog app IDs stay the technical IDs already in `config/apps.manifest.json` (`qassimz-draft`, `photodraft`, `fontdraft`, `filmcraft` and the rest), because installed copies read them. Display names follow his identity work, so `photodraft` shows as FotoDraft and `filmcraft` shows as MovieDraft when that lands. That is his rule from 6 Dec 2026, 18:19, applied here, not a new one.

## D2. No accounts and no sign-in; Draft is local and offline-first

**Decided 2026-12-12, restated as a red line by him the same night.**

Draft ships with no sign-in, no device limit and no entitlement check. The installer, the updater and the launcher work fully offline after the first download and never ask any server who the user is. The settings screen has no account section. Nothing in the app needs a network connection to work: with no network at all, everything except update checks behaves the same.

Reasoning: FontDraft's plan already took this route (no accounts or subscriptions at first, 9 Dec 2026), nothing in the engine can check entitlement today, and an account system would put a server, a privacy surface and a support queue in front of the first release. The container's job is to install and update. Licensing is a second product.

Forecloses: charging per app at launch, and any protection against copying. It also means accounts arrive later as a migration of installed copies rather than a feature switch, so the day licensing comes it has to come as a layer a build can run without.

## D3. Code signing is deferred until just before public shipping

**Decided 2026-12-12, restated by him the same night.**

Signing is deferred, not abandoned. Until just before public shipping, release builds are unsigned and show the Windows unknown-publisher warning, and no paid certificate is bought. The development flag `QASSIMZ_ALLOW_UNSIGNED_WORKER` stays debug-only and never ships. Update manifests and packages stay Ed25519-signed with keys we hold, and the Authenticode step stays in CI as a ready hook.

Deferred to when: just before public shipping, and settled then on the constraint that stands today, no money until sales ("مش معايا فلوس اصلا", 6 Dec 2026, 17:39–17:40, buy the certificate once sales start). This file does not pick that route; it records that the pick happens before shipping, not now.

Recorded conflict, still true, and still to be settled before shipping: on 6 Dec 2026 at 21:13 he said "هنستخدم التوقيع المجاني", use free signing. That route is not open while the code carries no open-source licence, which he settled on 12 Dec 2026: the repo is public during E0–E5, All Rights Reserved, and the free certificate programmes require an open-source licence. The fork before shipping is to open-source the code, pay for a certificate, or ship public with the unknown-publisher warning. Nothing here picks one.

Forecloses: MSIX, which waits on a certificate (6 Dec 2026), and a first install that runs without a warning. It also means v1 is not promised as signed.

## D4. Draft is Windows-only until the Windows product ships

**Decided 2026-12-12, following his instruction of the same day.**

Draft runs on Win32 and WebView2, so Windows is the only target: no macOS code, no Metal or CoreAudio path, and no Mac machine in the requirements. Nothing in Draft's own logic assumes Windows where not assuming it costs little, so the door stays open.

Reasoning: his instruction at 04:10 on 12 Dec 2026, that macOS leaves v1 scope entirely and Windows goes first until the engine and MovieDraft work, produce and export. Draft sits on the Windows host, so a Mac Draft cannot exist before a Mac host does.

Forecloses: a Mac release of Draft in v1, and any promise of one on the site or in the catalog.

## D5. Updates check on their own; downloading is a setting; applying waits for the user

**Decided 2026-12-12. Amended by him the same night: the automatic check stands as written, the download does not.**

Draft checks for updates on launch and every six hours after that. The check is automatic and stays automatic. Downloading is not: it is a setting that can be switched off, and it can be set to ask before downloading. When it is on, Draft downloads, verifies and stages the result. It applies on the next launch, or when the user chooses restart now. It never restarts an app under the user's hands, and it never applies an update to an app that is running. A download pauses itself automatically while a render or an edit is running, whatever the setting says. Delta patches come before channels: Stable and Beta stay off until delta works.

Zero cost and offline-first, checked: the check is a plain HTTPS GET for one static file. Nothing on our side has to run to answer it, no account or device identifier travels with it, and there is no telemetry in it. No network is a normal state rather than an error: a failed check is silent, nothing in the app waits on it, and the next one comes on the normal cadence. Downloads come from the same static host that serves the catalog (D1), so a download the user turns off is a download nothing else pulls in behind him.

Reasoning: a container that asks permission to check is a container the user stops opening, and a container that restarts an app mid-edit loses work he will hear about. On the download side, his reason, which should outlive the decision: limited data plans, and disk performance. Nothing large should move over his connection without him allowing it, and nothing large should move while the machine is busy rendering or editing.

His delta-updater direction (8 Dec 2026, 06:10–06:16: only the changed parts download) and his channels decision (deferred until after delta, 6 Dec 2026) both hold here.

Forecloses: silent restart, and any download the user has neither allowed by setting nor agreed to when asked.

## D6. Per-user install by default, elevation only when asked

**Decided 2026-12-12.**

Setup.exe installs per user under the local app-data directory by default, with no elevation for Draft or for the apps it installs. A machine-wide install is an explicit choice at install time and is the only path that asks for administrator rights. The install folder is still the user's choice.

Zero cost and offline-first, checked: setup needs no account and no server-side step to validate an install. It reads the catalog copy it carries and fetches the packages it installs over the same static HTTPS route as updates. There is nothing on our side for it to call.

Reasoning: every update is an install, and an updater that needs elevation is an updater that fails on a locked-down machine. The engine's per-app data, settings and cache folders are already per user, so a per-user default keeps one owner for the files.

Forecloses: installing for every user of a machine without choosing it, and writing into Program Files on the default path.

His earlier decision, unchanged: the install location stays the user's choice (6 Dec 2026).

## D7. The first first-party add-on is VOX FX, in MovieDraft; Draft ships the surface and no add-ons of its own

**Decided 2026-12-12.**

Draft's first release carries the add-ons surface: what is installed per app, enable, disable, remove. It ships no add-ons of its own. The first first-party add-on is VOX FX, delivered as a plugin package for MovieDraft after the Extension Host design is written and approved. No public SDK and no third-party submission in v1.

Delivery follows D1: an add-on package is a static file fetched over HTTPS like any other package and listed in the same signed catalog, so no add-on needs a backend or an account in v1.

Reasoning: his sequence on 6 Dec 2026 puts first-party add-ons before any SDK, and the Extension Host design does not exist yet. An honest empty surface beats a marketplace with one item in it.

Forecloses: an SDK, a marketplace and third-party add-ons before the Extension Host design, and any add-on that needs the CEP stack, which the engine does not carry.

## Recorded open: the three that are his

### O1. Identity and icons

Open, and his. He said on 6 Dec 2026, 22:52 that the identity is not decided, and on 11 Dec 2026, 18:02–18:04 that he is making a new identity himself. The three directions he was shown (مسوّدة، طبقة، نسخة) are reference only: never in the repo, never applied to a program.

### O2. Draft's own look

Open, and his, for the same reason. Draft's screens keep the provisional styling until he approves a design.

### O3. The shape of the library

Open, and his. This was written as a decision in the first draft, that the library is a read-only view of what is installed. He read it and put it back on his side on 12 Dec 2026 at 23:26: "ومعاهم شكل المكتبة لأنها قرار UX مش تقني", the shape of the library comes back to him because it is a UX decision, not a technical one.

So the library's shape is not decided here. The first draft's version stays as a proposal for him to take, change or drop, and nothing in it binds. It stays open until he decides it.

What closing them means: every screen in phases 1 to 8 takes its look from O1 and O2, and the library surface takes its shape from O3, so interface work before then is structure and behaviour, not final design. What does not depend on them: all of D1 to D7. No decision in this file waits on any of the three, and Phase 0 closes with all three still open.

## What this file does not change

His sentence, as he wrote it on 12 Dec 2026 at 23:26: "وطبعاً ده توثيق خطة بس — مفيش أي تنفيذ لكود Draft قبل ما نخلص أولوية المحرك وMovie Draft v1." This is documentation of a plan only, and no Draft code is written before the engine and MovieDraft v1 priority are done.

- The engine rule: the engine closes before any app starts. Nothing here starts Draft.
- Where the code goes: `apps/<name>/` beside `engine/` in `qassimz-core`, the shape he accepted on 11 Dec 2026, 19:22. Draft's own work lands in `apps/qassimz-draft/`, and this file changes no engine code.
- The repo: public during E0–E5, private before shipping, All Rights Reserved, no open-source licence.
- The gate: the updater does not exist and bulk transfer is designed but not built (`docs/ACCEPTED_OPEN_ITEMS.md`, issues #33 to #35). Draft cannot install or update anything until both land.

## Sources

His statements, dated in each section, come from WhatsApp on 5, 6, 7, 8, 9, 11 and 12 Dec 2026. The four red lines and the three open items are from his message of 12 Dec 2026 at 23:26:40 EET; the delegation of the technical decisions is his "اه تمام" at 23:20:57 in reply to the offer at 23:20:22. Repository facts were read from `qassimz-core` on 12 Dec 2026: `config/apps.manifest.json`, `docs/products/PRODUCT_MAP.md`, `docs/architecture/APPLICATION_MODEL.md`, `docs/ACCEPTED_OPEN_ITEMS.md`. Revised the same night to his correction: D1 rewritten to the static zero-cost route, D3 restated as deferred, the library moved out of the decided set. He approved the seven at 12 Dec 2026, 23:38 with two amendments, both applied here: D5's download made optional and self-pausing, and D1's route changed from GitHub Releases during E0–E5 to the static host alone, with experiments kept in Actions Artifacts.
