# QASSIMZ MASTER AUDIT — Unified Project Audit (Phase 00)

> **المرجع:** MASTER SPEC V2 (Master Prompt V2.1 + Engineering Playbook v2.0)
> **الترقيم المعتمد:** V2.1 — المراحل 0–13
> **التاريخ:** 2026-11-29
> **النطاق:** الفحص العميق لمستودع `qassimz-monorepo` بالكامل + جرد سريع لباقي مستودعات حساب `ahmedqassimtv-commits` على GitHub
> **الحالة:** مسودة تدقيق (Phase 00) — لا كود جديد، لا تعديل على التطبيقات الحالية، لا CMake، لا مكتبات فارغة
> **المستودع المستهدف:** `qassimz-core` — أُنشئ أثناء هذا التدقيق (2026-11-29 05:36 EET)، خاص (Private)، فارغ، 0 commit

---

## 1. الخلاصة التنفيذية — حالة المشروع الفعلية

1. **المشروع الحالي حقيقي وعامل، وليس خططًا على ورق.** 17 مستودعًا كلها تحوي كودًا عاملًا (بما فيها QassimChannel موقع الويب، وqassimz-studio بلغة Rust، وqassimz-study الذي صار تطبيق Electron). لا يوجد مستودع "هيكلي فقط" غير `qassimz-core` نفسه (فارغ).
2. **الـ monorepo هو المركز الحالي:** Hub 2.2.0 + Fonts 0.1.3 + Thumbs 1.4.3 + حزمة delta-updater 1.1.0، مع CI ذكي (affected-only) وبوابات صارمة، وكل الاختبارات خضراء (Hub 43، Fonts 134، Thumbs 11، الحزمة 22، سكربتات CI 14). آخر HEAD على main هو `12871e42` (2026-11-29 03:17 UTC).
3. **محرك التحديث هو أقوى أصل قابل لإعادة الاستخدام:** `delta_updater.py` (1,070 سطر، 44,377 بايت، SHA-256 `7bffe981…`) متطابق بايتًا بايتًا في التطبيقات الثلاثة، مع اختبارات تكافؤ 22/22، وصيغة QPKG موثقة، وتفعيل ذري مع rollback. هذا هو المرشح الأول للنقل إلى C++ (qcore-updater).
4. **أخطر فجوة أمنية حية: التحديثات غير موقّعة.** لا يوجد توقيع في أي مكان في مسار التحديث؛ `verify_authenticode` موجود لكنه يتسامح مع الملفات غير الموقّعة ولا يوجد عنصر كتالوج واحد يطلب التوقيع؛ و`manifest.json` يُجلب عبر HTTPS دون تثبيت hash في 12 من 14 عنصرًا — قناة التحديث تعتمد على سلامة البايتات (SHA-256) حيثما وُجد التثبيت، لا على إثبات المصدر.
5. **ملف `publish-staged-packages.yml` الخطير استُخدم فعلًا 3 مرات** (26 نوفمبر 18:57–18:59 EET) قبل أن يعطّله المالك ويُحذف من شجرة الـ pilot. حالة حذفه من المستودع الأصلي `qassimz-hub` غير مؤكدة — تحقق قبل الادعاء.
6. **Fonts هو السطح السحابي الوحيد:** مشروع Supabase حي (URL + مفتاح publishable مضمّن في التطبيق بالتصميم)، جلسات مختومة بـ DPAPI محليًا، وRLS يعزل بيانات كل مستخدم. لكن: لم يُؤكد تطبيق `schema.sql` حيًا، ولا تفعيل تأكيد البريد، ولا توجد مزامنة ثنائية الاتجاه.
7. **لا توجد C++ ولا CMake ولا SQLite ولا FFmpeg في الـ monorepo أصلًا.** كل شيء Python 3.12 + TypeScript/React 19 + C# (Thumbs shell فقط، .NET Framework 4.8). الفجوة بين الواقع الحالي وSPEC V2 هي فجوة بناء منصة جديدة، لا فجوة ترقية تدريجية صغيرة.
8. **لا يوجد نظام تفعيل أو ترخيص.** لا مفاتيح ترخيص ولا entitlements في أي مكان — لا شيء يُرحَّل في هذا الباب، ولا شيء يعيق الترحيل.
9. **واجهات React/TypeScript هي الأصل الثاني القابل لإعادة الاستخدام:** ثلاث واجهات حديثة (Vite + Tailwind 4) يمكن الاحتفاظ بها كما هي داخل مضيف Win32 + WebView2 — وهذا ما تنص عليه المواصفات.
10. **قيد التحقق:** بيئة العمل الحالية Linux بلا MSVC — بناء واختبار كود C++ الخاص بويندوز سيتم عبر GitHub Actions (`windows-latest`) أو جهاز المالك فقط، من Phase 1 فصاعدًا. Phase 00 نفسها لم تحتج MSVC.

---

## 2. النطاق والمنهج

### 2.1 ما فُحص

| المصدر | الطريقة | التاريخ |
|---|---|---|
| `qassimz-monorepo` (محلي `~/workspace/qassimz-monorepo`) | قراءة الشجرة والكود والاختبارات والـ workflows والتوثيق (قراءة فقط) | 2026-11-29 |
| `qassimz-monorepo` (ريموت main) | GitHub connector: `list_commits` + `get_file_contents` — التحقق من HEAD والملفات والإصدارات | 2026-11-29، HEAD `12871e42` |
| باقي مستودعات `ahmedqassimtv-commits` | `search_repositories` (إجمالي 18) + `get_file_contents` للجذر + `list_commits` لكل مستودع | 2026-11-29 ~05:36–05:38 EET |
| التقارير السابقة | `qassimz-phase-0-audit-2026-11-28.md`، `qassimz-ui-0-audit-2026-11-28.md`، `qassimz-gates-decision-report-2026-11-29.md` + ملفات `qassimz-gate*-findings.md` الخمسة، `qassimz-monorepo-pilot-design-2026-11-29.md`، `qassimz-handover-to-agent-2026-11-29.md`، خطتا Phase 5 وPhase 6، `~/MEMORY.md` | 2026-11-29 |

### 2.2 قواعد الإثبات المتبعة

- كل رقم في هذا التقرير إما موثّق (مسار ملف، SHA، إصدار، رابط تشغيل) أو موسوم **UNKNOWN** مع ما يلزم لحسمه.
- لم تُخترع أي نتيجة بناء أو اختبار أو benchmark. أعداد الاختبارات أعداد ثابتة (`def test*`) أو نتائج تشغيل موثقة بروابط، لا تقديرات.
- الحقائق المثبتة في التقارير السابقة نُقلت مع الاستشهاد بها ولم تُعاد اشتقاقها؛ وما تغيّر منذ كتابتها سُجّل صراحة في §3.3.
- النسخة المحلية من الـ monorepo متأخرة عن الريموت بـ 9 commits على مستوى الرسم البياني (local HEAD `0bb7a8e`، وهو commit مزامنة محلي فقط) لكنها **متطابقة بايتًا بايتًا مع الريموت `12871e42`** في كل الملفات التي قورنت (9 ملفات). المرجع المعتمد في هذا التقرير هو **ريموت main `12871e42`**.

---

## 3. جرد المستودعات — حساب `ahmedqassimtv-commits`

**الإجمالي: 18 مستودعًا** (17 في البحث الأول + `qassimz-core` الذي أُنشئ أثناء الجرد نفسه). كل مستودعات الكود الـ 17 حكمها **REAL WORKING CODE** (شجرة كود متعددة المجلدات + commits حقيقية) — الحكم يعني وجود كود عامل، لا أن البناء تم التحقق منه (لم يُشغَّل أي بناء في هذا التدقيق). لا يوجد مستودع هيكلي فقط أو خطط فقط غير `qassimz-core` الفارغ. كل المستودعات 0 stars، 0 forks، 0 open issues. الحجم (size) **UNKNOWN** للجميع — حقل الحجم لم يرجع في نتائج البحث ولم تُخترع أرقام.

### 3.1 الجدول

| # | المستودع | الظهور | اللغة الأساسية | آخر commit (UTC) | الحكم |
|---|---|---|---|---|---|
| 1 | QassimChannel | public | JavaScript | `955bc04` — 2026-11-24 | REAL WORKING CODE (موقع qassimz، React + Vite) |
| 2 | qassimz-captions | private | JavaScript | `f5be28c` — 2026-11-28 19:02 | REAL WORKING CODE (CEP + Python + tests) |
| 3 | qassimz-footage | private | JavaScript | `75401db` — 2026-11-28 19:02 | REAL WORKING CODE (CEP + tests) |
| 4 | qassimz-studio | private | Rust | `09a2ff0` — 2026-11-28 08:01 | REAL WORKING CODE (محرر/مستودع Rust؛ ملاحظة: العمل على Studio ملغى بقرار المالك 2026-11-26) |
| 5 | qassimz-mogrt-hub | private | JavaScript | `c88c0bf` — 2026-11-28 19:02 | REAL WORKING CODE (CEP) |
| 6 | qassimz-vox-fx | private | HTML | `f7ab604` — 2026-11-28 19:02 | REAL WORKING CODE (CEP + AI + presets) |
| 7 | qassimz-producer | public | JavaScript | `62eb0ae` — 2026-11-28 08:01 | REAL WORKING CODE (Python app + spec) |
| 8 | qassimz-music | public | JavaScript | `398013e` — 2026-11-28 08:01 | REAL WORKING CODE (Python app + spec) |
| 9 | qassimz-organizer | public | Python | `54148f9` — 2026-11-28 08:01 | REAL WORKING CODE (Python + pywebview) |
| 10 | qassimz-export | private | JavaScript | `ace561e` — 2026-11-28 19:02 | REAL WORKING CODE (CEP) |
| 11 | qassimz-monorepo | private | Python | `12871e42` — 2026-11-29 03:17 | REAL WORKING CODE (موضوع الفحص العميق §4) |
| 12 | qassimz-hub | public | Python | `37e8ff1` — 2026-11-29 03:12 | REAL WORKING CODE (الأصل؛ تقدّم بعد الـ pilot — commit مزامنة كتالوج) |
| 13 | qassimz-mogrt-maker | private | JavaScript | `8acfda4` — 2026-11-28 19:02 | REAL WORKING CODE (CEP) |
| 14 | qassimz-study | private | HTML | `0bde4ef` — 2026-11-28 19:02 | REAL WORKING CODE (صار تطبيق Electron: `main.js`، `preload.js`، `app/`) |
| 15 | qdm | private | Python | `17325c9` — 2026-11-28 08:01 | REAL WORKING CODE (مدير تنزيلات + extension) |
| 16 | qassimz-thumbs | public | Python | `7a8bc2c` — 2026-11-28 19:18 | REAL WORKING CODE (الأصل؛ + C# shell) |
| 17 | qassimz-fonts | public | Python | `e767e34` — 2026-11-28 23:31 | REAL WORKING CODE (الأصل؛ إصلاح `/api/sync` 501) |
| 18 | qassimz-core | private | — (فارغ) | لا commits | **EMPTY** — أُنشئ 2026-11-29 03:36:13Z أثناء هذا التدقيق؛ الوصف: «QASSIMZ Core — native C++20 desktop platform (shared engine, Guardian, isolated workers, secure updates); experimental»؛ جذر API يرجع 409 "Git Repository is empty" |

### 3.2 حقائق سلبية مؤكدة (مهمة مثل الإيجابية)

- **`glasstube-liquid-desktop` غير موجود — مؤكد الحذف.** البحث الموجّه `glasstube user:ahmedqassimtv-commits` يرجع `total_count: 0`، ولا يظهر في القائمة الكاملة. (حُذف 2026-11-29 ~01:22 EET بقرار المالك.)
- **مستودع `qassimz` (بدون لاحقة) غير موجود.** بحث `qassimz in:name` يرجع 15 مستودعًا كلها `qassimz-*` — لا يوجد مستودع بالاسم المجرّد. (D-09 حُسمت سلبًا لهذا الشق.)
- **الأسماء المجرّدة `captions`، `export`، `mogrt-hub`، `footage`، `mogrt-maker` غير موجودة.** توجد فقط نسخ `qassimz-` منها.
- **لا يوجد `qassimz-qdm`.** مدير التنزيلات اسمه `qdm` فقط.
- **نمط النشاط:** 13 من 17 مستودع كود آخر commit لها 2026-11-28 (موجتان: تحديثات README/docs ~08:01 UTC، وميزة الـ in-app updater ~19:02 UTC)؛ QassimChannel آخرها 2026-11-24؛ الـ monorepo والـ hub الأصلي تقدّما في 2026-11-29 (~03:12–03:17 UTC).
- **التقسيم:** 11 private مقابل 7 public. الـ public هي: QassimChannel، qassimz-producer، qassimz-music، qassimz-organizer، qassimz-hub، qassimz-thumbs، qassimz-fonts.

### 3.3 ما تغيّر منذ التقارير السابقة (تصحيحات ملزمة)

هذه النقاط كانت صحيحة وقت كتابتها ثم تغيّرت — أي استشهاد بها بصيغتها القديمة خطأ:

1. **«29 فشل مقابل 0 نجاح» في CI — استنتاج خاطئ.** الصحيح: 29 بريد فشل في النافذة 2026-11-18 → 2026-11-29؛ صفر بريد نجاح لا يعني صفر نجاح (Gmail يستلم إشعارات الفشل فقط). (Gate 1 §5؛ gates report V-02.)
2. **«`verify_authenticode` موجود فقط على الفرع المحذوف» — خطأ.** موجود على `origin/main` منذ `0c8e6e5` (v2.2.0). (Gate 3/4 §5.)
3. **«تخطّي الـ hash الصامت في كل مكان» — أُصلح جزئيًا.** أُصلح في تنزيلات مثبّت Hub على `origin/main`؛ ما زال حيًا في `library.py:160` (نماذج Whisper الثلاثة) وفي fallback الـ full-setup لـ Fonts/Thumbs. (Gate 3/4 §2.1.)
4. **«باتش المزامنة السحابية لـ Fonts لم يصل GitHub» — قديم.** الباتش على main منذ `11699bb4696e` (v0.1.3، 2026-11-28 19:19 EET).
5. **«9 مستودعات خاصة غير مرئية للـ connector» — تغيّر.** الـ GitHub App صار بصلاحيات كاملة؛ كل المستودعات الخاصة مقروءة (D-05).
6. **«سبب فشل CI مجهول» — أُغلق لـ Hub.** السبب كان اختبارًا قديمًا (`test_catalog_contains_all_14_products`)؛ التشغيل #42 أخضر. لم يُحسم ما إذا كانت Fonts/Thumbs/Organizer تشترك في السبب.
7. **«الـ SHA الذهبي `ce9fa6f4…`» — مرجع قديم.** الحالي `7bffe981…` (v1.1.0)؛ الأول مرجع الاستيراد v1.0.0 فقط (§6.1).
8. **«لا نعرف إن كان `publish-staged-packages.yml` قد شُغّل» — حُسم: شُغّل 3 مرات بنجاح** (26 نوفمبر 18:57–18:59 EET).
9. **«الـ monorepo تصميم فقط» — تجاوزه الواقع.** المستودع حي والمراحل 0–6 نفذت؛ HEAD الآن `12871e42` (وليس `c63c8867`).
10. **«الـ draft والـ tag الخاصان بـ Phase 6 موجودان» — أُغلقا.** حُذفا معًا ~05:09 EET بقرار المالك؛ 0 releases، 0 tags، وmain سليم.
11. **«`qassimz-core` غير موجود» — تغيّر أثناء هذا التدقيق.** أُنشئ 2026-11-29 05:36 EET (خاص، فارغ).
12. **«المزامنة كل 10 دقائق» — تصحيح:** `sync-packages.yml` يعمل كل 6 ساعات (`cron 0 */6 * * *`)، لا كل 10 دقائق.

---

## 4. الفحص العميق — `qassimz-monorepo`

المرجع: ريموت main `12871e42` (2026-11-29 03:17 UTC). الهيكل: `apps/hub/` + `apps/fonts/` + `apps/thumbs/` + `packages/delta-updater/` + `tooling/ci/` + `docs/` + `.github/workflows/` (4 ملفات).

### 4.1 اللغات ونقاط الدخول

| الطبقة | التقنية | الدليل |
|---|---|---|
| الباك إند (التطبيقات الثلاثة + الحزمة + سكربتات CI) | **Python 3.12** (`.python-version: 3.12`) | `app/` في كل تطبيق؛ `qassimz_delta` 1,095 سطر بايثون؛ `tooling/ci` 553 سطرًا |
| الواجهات (الثلاثة) | **TypeScript + React 19 + Vite + Tailwind CSS 4**؛ Node 22 (`.nvmrc: 22`) | `apps/<app>/frontend/`؛ `tsc --noEmit && vite build` |
| Shell/Viewer (Thumbs فقط) | **C# (.NET Framework 4.8)** | `src/Shell/QassimzThumbs.Shell.csproj` (COM thumbnail provider: `Extractor.cs`، `ThumbnailProvider.cs`) + `src/Viewer/QassimzThumbs.csproj` (WinExe) + `QassimzThumbs.sln` |
| أي C++ / CMake / MSVC / vcpkg | **لا يوجد** (صفر نتيجة بحث) | — |

- **أسطر بايثون (تقريبي، `app/` فقط):** Hub 5,011؛ Fonts 2,954؛ Thumbs 1,806.
- **نقاط الدخول:** `apps/hub/app/main.py:85` (`main()`)، `apps/fonts/app/main.py:396`، `apps/thumbs/app/main.py:242`؛ مشغّلات رفيعة `run_fonts.py` و`run_thumbs.py`.
- **نموذج الواجهة:** الثلاثة يستخدمون **pywebview** (`webview.create_window`) فوق **خادم HTTP محلي مربوط على 127.0.0.1** مع session token لكل تشغيل. منفذ IPC أحادي النسخة لـ Hub: `49617` (`apps/hub/app/main.py:21`)؛ Fonts: `8765` عبر `QZ_PORT` (`apps/fonts/app/server.py:810`)؛ منفذ Thumbs **UNKNOWN** (لم يُعثر عليه ببحث سريع).

### 4.2 البناء والتغليف

- **PyInstaller** — ملف `.spec` لكل تطبيق (`console=False`)؛ `pathex` يتضمن `../../packages/delta-updater` (وهذا ما يجعل الـ shim يُحزم دون PYTHONPATH). Hub يضيف `hiddenimports=["pystray._win32"]`.
- **Inno Setup 6** — `installer/setup.iss` لكل تطبيق: `AppId=QASSIMZ.Hub` / `QASSIMZ.FONTs` / (Thumbs: AppName مؤكد، سطر AppId لم يُتحقق بالكامل)، الإصدار عبر `/DAppVer`، التثبيت في `{localappdata}\Programs\QASSIMZ <App>`، `ArchitecturesAllowed=x64compatible`، المخرجات `QASSIMZ-<App>-Setup-{#AppVer}.exe`. ملف `Arabic.isl` يُجلب من `raw.githubusercontent.com/jrsoftware/issrc` وقت البناء **دون فحص hash**، والفشل يُبتلع (انظر §9).
- **Vite** — Hub: `outDir: ../app/ui` (+ سكربت prune بعد البناء)؛ Fonts: `outDir: dist`؛ Thumbs: `outDir: ../app/ui`.
- **مخرجات CI لكل workflow بناء:** Setup `.exe` + Portable `.zip` + `manifest.json` + `.qpkg` — تُرفع كـ workflow artifacts فقط. **النشر التلقائي معطّل (خطوات النشر معلّقة كتعليقات) في الـ workflows الثلاثة** — لا releases ولا tags ينشئها CI.
- **ملاحظة سلسلة إمداد:** workflowا Fonts وThumbs **ينزّلان `qpkg_packager.py` من مستودع `qassimz-hub` الحي وقت البناء** (`Invoke-WebRequest https://raw.githubusercontent.com/.../qassimz-hub/main/tools/qpkg_packager.py`)؛ workflow الـ Hub وحده يستخدم النسخة المضمّنة `apps/hub/tools/qpkg_packager.py`. (انظر §9.1.)

### 4.3 الاعتماديات

- **Python (`requirements.txt` — كلها `>=` عائمة، بلا lockfile):** Hub: `pywebview>=5.3`، `pystray>=0.19.5`، `Pillow>=10.0.0`، `certifi>=2024.0.0`. Fonts: `pywebview>=5.3.2`، `fontTools>=4.55.0`، `pystray>=0.19.5`، `Pillow>=10.4.0`. Thumbs: `pywebview>=5.3.2`، `Pillow>=10.4.0`. وفي CI: `pyinstaller` و(Hub فقط) `playwright`.
- **npm:** React 19، `motion` (12.x)، `lucide-react`، Tailwind 4 + `@tailwindcss/vite`؛ Hub يضيف `@tanstack/react-virtual`، `cmdk`، `driver.js`، `@floating-ui/dom`؛ Fonts مثلها دون `driver.js`؛ Thumbs minimal. Vite 6.3.5 (Hub) مقابل 7.2.2 (Fonts, Thumbs)؛ TypeScript 5.8.3 (Hub) مقابل 5.9.3 (الآخران).
- **Native:** WebView2 — عبر pywebview على ويندوز، إضافة إلى NuGet `Microsoft.Web.WebView2 1.0.2903.40` في Thumbs Viewer. **لا FFmpeg** (فقط تعليق في `apps/hub/app/detector.py:385` عن "Check optional AI / FFmpeg readiness")، **لا SQLite** (صفر نتيجة)، **لا vcpkg / CMake / MSVC / MSBuild** (صفر نتيجة).

### 4.4 الاختبارات (أعداد موثقة)

أعداد ثابتة (`def test*`) — موثقة، وليست نتائج تشغيل:

| الحزمة | ملفات الاختبار | عدد الاختبارات |
|---|---|---|
| Hub (`apps/hub/tests/`) | 6 | **43** |
| Fonts (`apps/fonts/tests/`) | 8 | **134** |
| Thumbs (`apps/thumbs/tests/`) | 1 | **11** |
| delta-updater (`packages/delta-updater/tests/test_equivalence.py`) | 1 | **22** (T-01…T-09، unittest من stdlib فقط) |
| tooling/ci (`tooling/ci/test_affected.py`) | 1 | **14** |
| Hub E2E (`apps/hub/e2e_tests/`) | 5 (tier1 12، tier2 11، tier3 5، tier4 5، harness-self 8) | **41** (لا يشغّلها CI على main في المستودع الأصلي) |

- التشغيل الحي في الـ sandbox (Linux) طابق Hub (43) والحزمة (22) وسكربتات CI (14)؛ أما Fonts/Thumbs/E2E فترفض التشغيل خارج مسار مشروعها (حارس "Path must be within the project").
- **سجل CI الموثق (روابط تشغيل في MEMORY.md):** بعد إصلاح YAML، كل التشغيلات خضراء: #3 على `b8b806f`، #4 على `2cefe02d`، #5 على `68d675d6`، #6 على `864c1412` (Hub 76.5 MB، Thumbs 56.7 MB، Fonts 63.8 MB). `test-delta-updater` #1 فشل (غياب PYTHONPATH) وأُصلح في `5ae0d2d`؛ #2 ناجح (28 ثانية). تشغيلا Phase 6: Build Hub #10 على الـ tag (محاولة 1 فشلت باختبار splash، محاولة 2 نجحت).
- **اختبارات E2E المتقلبة (flaky) — مثبتة:** اختبارا `theater` (`test_install_theater_active_and_minimized_strip`، `test_ui_e2e.py:265`) و`splash` (`test_splash_screen_and_wordmark_transform_box`، `test_ui_e2e.py:59`) فشلا مرة واحدة لكل منهما في 3 تشغيلات على نفس الـ commit `c63c8867`، ونجحا بإعادة التشغيل — سباق توقيت في بيئة Actions، لا انحدار كود. (روابط التشغيل في MEMORY.md، قسم Phase 6.)

### 4.5 CI — الـ workflows الأربعة وبواباتها

| الـ workflow | المحفّزات | ما يفعله |
|---|---|---|
| `build-hub.yml` | push main + tags `hub-v*` + PR؛ `paths: apps/hub/**, packages/delta-updater/**, tooling/ci/**`؛ `workflow_dispatch` | job إصدار (Ubuntu، يقرأ `VERSION` من `server.py`) + job بناء (Windows): Node 22 `npm ci` + build، Python 3.12، بوابة `check_versions.py`، `affected.py` (سجل فقط)، `unittest discover`، Playwright Chromium + E2E، PyInstaller، Inno Setup، تعبئة qpkg (الأداة المضمّنة)، رفع artifacts (منها `catalog.json`). النشر معلّق. |
| `build-fonts.yml` | نفس الشكل؛ tags `fonts-v*`؛ الإصدار من `APP_VERSION` | مثل Hub؛ ينزّل `qpkg_packager.py` من مستودع hub الحي؛ النشر + dispatch الكتالوج معلّقان. |
| `build-thumbs.yml` | نفس الشكل؛ tags `thumbs-v*` | مثل Hub + خطوة .NET 8 SDK تبني Shell DLL (net48) وتضعها في `dist/app/shell/<ver>/QassimzThumbs.Shell.dll`؛ ينزّل `qpkg_packager.py` من hub الحي؛ النشر + dispatch معلّقان. |
| `test-delta-updater.yml` | push/PR على `packages/delta-updater/**` + `tooling/ci/**`؛ مصفوفة windows-latest + ubuntu-latest؛ stdlib فقط | اختبارات التكافؤ ← اختبارات سكربتات CI ← بوابة `check_package_sha.py` ← بوابة `check_versions.py` ← `affected.py`. بلا بناء أو نشر. |

**البوابات (موثقة في `tooling/ci/`):**
- `check_versions.py` (صارم): `VERSION` == ثابت الكود == `package.json`؛ تثبيت `DELTA_UPDATER_VERSION` == إصدار الحزمة؛ الـ tag يجب أن يحمل بادئة تطبيق معروفة، والـ tag العاري `vX.Y.Z` يفشل. **الفجوة المعروفة:** يتحقق من صيغة الـ tag فقط — لا يتحقق من مساواة الـ tag لإصدار `VERSION` (متطلب التصميم §6.1 غير منفذ؛ مؤجل إلى R-12).
- `check_package_sha.py`: يتحقق من SHA-256 الذهبي لـ `delta_updater.py` بعد تطبيع CRLF→LF، ويمنع أي استيراد عبر التطبيقات (`from apps.…`).
- `affected.py`: خريطة اعتماديات كبيانات؛ معلوماتية فقط ولا تُفشل أبدًا. القواعد: تغيير الحزمة → التطبيقات الثلاثة؛ تغيير تطبيق → هو وحده؛ `docs/**`/`*.md` → لا شيء؛ `tooling/ci/**` → اختبارات CI نفسها.
- **اختبارات حية A/B/C مثبتة (MEMORY.md، قسم Phase 5):** A — تعديل `docs/DECISIONS.md` وحده → **0 تشغيلات** (commit `16e27854`)؛ B — تعديل `packages/delta-updater/README.md` وحده → **4 تشغيلات كلها ناجحة** (commit `55008729`؛ Build Hub #8 46214414328، Fonts #8 46214414348، Thumbs #8 46214414378، Test Delta Updater #4 46214414340)؛ C — تعديل `apps/thumbs/CHANGELOG.md` وحده → **تشغيل واحد** (Build Thumbs #9 46214677225، commit `a526374e`).
- **حادثة YAML موثقة:** أول 6 تشغيلات pilot فشلت قبل أي job لأن GitHub رفض الملفات: «you may only define one of `paths` and `paths-ignore`» — الجمع بينهما في نفس الحدث غير صالح. الإصلاح `b8b806f` (حذف كل `paths-ignore`). القاعدة الملزمة: لا يُعاد إدخال `paths-ignore:` أبدًا.

### 4.6 الإصدارات (موثقة ضد ريموت main — متطابقة)

| المصدر | القيمة |
|---|---|
| `apps/hub/VERSION` / `server.py:47 VERSION` / `frontend/package.json` | **2.2.0** |
| `apps/fonts/VERSION` / `app/__init__.py APP_VERSION` / `frontend/package.json` | **0.1.3** |
| `apps/thumbs/VERSION` / `app/__init__.py APP_VERSION` / `frontend/package.json` | **1.4.3** |
| `packages/delta-updater/VERSION` | **1.1.0** |
| تثبيتات `DELTA_UPDATER_VERSION` (التطبيقات الثلاثة) | **1.1.0** |

### 4.7 ملاحظات أخرى موثقة

- **Adobe CEP/UXP — كشف وتثبيت فقط، لا كود إضافات في الـ monorepo.** Hub `detector.py` يقرأ إضافات CEP المثبتة (`%PROGRAMFILES%\Common Files\Adobe\CEP\extensions\<id>`، `CSXS/manifest.xml`) وإضافات UXP (`%APPDATA%\Adobe\UXP\Plugins\External|Custom`)، و`installer_runner.py` فيه `install_ccx()` لحزم `.ccx`. عناصر الكتالوج vox-fx/captions/footage/mogrt-hub/mogrt-maker/export تحمل `detection.cep_bundle_id` (`com.qassimz.voxfx`، `com.qassimz.captions`، `com.qassimz.footage`، `com.qassimz.mogrthub`، `com.qassimz.mogrtmaker`، `com.qassimz.export`).
- **لا يوجد كود qdm / organizer / music / producer / study في الـ monorepo** — `apps/` تحوي hub وfonts وthumbs فقط. التطبيقات الـ 11 الأخرى موجودة كعناصر كتالوج + أيقونات في Hub فقط.
- **بقايا قديمة:** أيقونات `glasstube-liquid-desktop` ما زالت في `apps/hub/catalog/icons/` و`apps/hub/app/ui/icons/` رغم حذف التطبيق — تنظيف مؤجل.
- **مزامنة كتالوج Hub:** `tools/sync_releases.py` + `scripts/sync_releases_to_hub.py` تعكسان أصول الإصدارات (روابط + أحجام + SHA-256) في `catalog.json` من إصدارات مستودع hub الحي.
- **`docs/IMPORT.md` موسوم "PARTIAL — paused mid-Phase 1"** — سجل الاستيراد غير مكتمل كتابةً.
- مجلدات workflows قديمة لكل تطبيق (`apps/hub/.github/workflows/build.yml` + `sync-packages.yml`، `apps/fonts/.../build.yml`، `apps/thumbs/.../build.yml`) ما زالت موجودة لكنها **خاملة** (GitHub يشغّل فقط `.github/workflows` الجذري). الـ `sync-packages.yml` الخاص بـ Hub (cron كل 6 ساعات + dispatch) لم يعمل إلا في المستودع المستقل القديم.

---

## 5. نظام التحديث — الفحص العميق

### 5.1 محرك الدلتا (`packages/delta-updater/`)

- **الملف:** `qassimz_delta/delta_updater.py` — **1,070 سطرًا، 44,377 بايت، SHA-256 `7bffe981874d60cce043012b6b54e63cc0396b33c5beae957e3f91b26b3150cd`** — مطابق لـ `GOLDEN_SHA256` (السطر 1 = الـ SHA، السطر 2 = `44377`) ومطابق على ريموت main. Stdlib خالص (+ `certifi` اختياريًا لـ SSL). `FORMAT_VERSION = 1`؛ الـ UA الافتراضي `UA = "QASSIMZ-Hub-Delta/1.5"` (سطر 44).
- **التوصيل:** shim رفيع يعيد التصدير فقط في `apps/{hub,fonts,thumbs}/app/delta_updater.py` (بلا منطق). نقاط الإنشاء: Hub `cc_updater.py:331` و`installer_runner.py:857` بقيم `user_agent="QASSIMZ-Hub-Delta/1.5"`، `app_id="qassimz-hub"`؛ Fonts `updater.py:126,174` بقيم `user_agent="QASSIMZ-Fonts-Delta/1.5"`، `app_id="qassimz-fonts"`؛ Thumbs `updater.py:128,177` بقيم `user_agent="QASSIMZ-Thumbs-Delta/1.5"`، `app_id="qassimz-thumbs"`.
- **التدفق (`apply_delta_update`، سطر 673):** فحص مسبق (مجلد التثبيت موجود + قابل للكتابة) ← جلب `manifest.json` من `candidate_manifest_urls` (رابط مباشر `delta_manifest_url`، وإلا `https://github.com/{repo}/releases/download/v{ver}/manifest.json`) ← `compute_plan` يقارن الشجرة المثبتة ← جلب الأجزاء المتغيرة فقط (chunks 64 KiB عبر HTTP `Range`، معالج يحفظ الـ redirects، دمج النطاقات المتجاورة، دفعات 4 MiB، متوازٍ) ← **التحقق من SHA-256 لكل chunk ولكل ملف كامل قبل لمس مجلد التثبيت** ← staging في مجلد مؤقت تحت الـ cache ← **تبديل ذري** (`os.replace` عبر ملف مؤقت بجانب الهدف) مع مجلد نسخة احتياطية `.qassimz-delta-backup-<pid>-<ns>` و**rollback تلقائي** (استعادة النسخ، حذف الملفات المضافة) عند فشل الكتابة/التبديل ← كتابة ختم `.qassimz-version.json` + تحديث `DisplayVersion` في HKCU Uninstall (best-effort). أي عدم أهلية/فشل يرجع `fallback_needed=True` فينتقل المتصل إلى `Setup.exe` الكامل.
- **التحقق من الـ manifest (`validate_manifest`، سطر 136):** الجذر كائن؛ `format_version == 1`؛ `compression` في (`zlib`، `zstd`)؛ `qpkg_filename` اسم ملف مجرّد (لا `/` أو `\` أو `..`)؛ `qpkg_size >= 8`؛ قائمة `files` بلا مسارات مكررة، وكل `sha256` يجب أن يكون 64 خانة hex، و`raw_size >= 0`. تثبيت اختياري لـ SHA-256 الخاص بالـ manifest: `fetch_manifest` يفرض `delta_manifest_sha256` عندما يحمله عنصر الكتالوج.
- **التقليم (pruning):** مسيّج على `app/` و`_internal/` و`tools/` + قائمة امتدادات مسموحة (`.py/.pyc/.pyd/.dll/.exe/.js/.css/.html/.json/.png/.jpg/.jpeg/.webp/.svg/.ico/.woff/.woff2/.ttf/.txt/.md/.map/.qml/.xml`)، بنسبة sanity 0.5 وحد أدنى 40.
- **التاريخ:** النسخة v1.0.0 كانت SHA `ce9fa6f4c6b52c0cc32f41b48ed13ab4060866e78eb3d7c9898ca3c4f4e31f46` (44,253 بايت، 1,068 سطر، blob `5545b6b5…`) — متطابقة بايتًا بايتًا في المستودعات الثلاثة على GitHub main وقت الفحص. التغيير إلى `7bffe981…` (v1.1.0) مقصود وموثق في Phase 4: إضافة معاملَي `user_agent`/`app_id` + تحييد الـ docstring. **لا يُستشهد بـ `ce9fa6f4…` كمرجع حالي.**

### 5.2 صيغة QPKG (`apps/hub/tools/qpkg_packager.py`، 779 سطرًا)

- Magic: `b"QPKG\x00\x01\x00\x00"`، `FORMAT_VERSION = 1`، chunks 64 KiB (`DEFAULT_CHUNK_SIZE = 65536`)، SHA-256 لكل chunk ولكل ملف كامل، ضغط `zlib` افتراضيًا (`zstd` اختياري).
- حقول `manifest.json`: `format_version, app_id, version, compression, chunk_size, chunk_threshold, qpkg_filename, qpkg_size, qpkg_sha256, total_raw_size, file_count, files[]`.
- الأمر الفرعي `verify` يعيد التحقق من مخطط الـ manifest وسلامة المسارات ورأس QPKG والـ hash وكل ملف/chunk.

### 5.3 الكتالوج (`apps/hub/catalog.json`)

- `schema_version: 1`، `updated_at: 2026-11-28T22:34:56Z`، `hub_repo: ahmedqassimtv-commits/qassimz-hub` (**المستودع الحي، لا الـ monorepo** — كتالوج الـ pilot بيانات اختبار فقط حسب تعليقات الـ workflow).
- عنصر `hub` يحمل الإصدار **2.0.1 (قديم مقابل الكود 2.2.0)** لكن `delta_manifest_url` فيه يشير إلى إصدار v2.2.0. **14 عنصرًا؛ 2 من 14 فقط تحمل `delta_manifest_sha256`** (thumbs وfonts). **لا عنصر يضبط `require_signature`.**
- `delta_manifest_sha256` موجود لـ thumbs+fonts فقط؛ `portable_sha256` غائب عن الجميع (0/14). (Gates report V-17.)

### 5.4 التوقيع — غير موجود عمليًا

- `verify_authenticode` موجود في `apps/hub/app/installer_runner.py:44` (WinVerifyTrust عبر ctypes + فحص ناشر PowerShell يشترط `"QASSIMZ"`)، لكن: فشل PowerShell يُبتلع (`pass` ← يرجع `"valid"`)، **لا فحص إلغاء** (`WTD_REVOKE_NONE`)، غير ويندوز يرجع دائمًا `"unsigned"`، والأخطاء غير `RuntimeError` عند موقع الاستدعاء تصير `sig_state = "unknown"` ويستمر التثبيت. يُستدعى **فقط** في مسار مثبّت التطبيقات الفرعية (`installer_runner.py:1177-1182`)؛ **أبدًا** في التحديث الذاتي لـ Hub أو تثبيت `.ccx` (يتجاوز الفحص كليًا) أو الدلتا أو hot-patch/core-swap أو Fonts/Thumbs. البوابة opt-in: `require_signed_installers` افتراضيًا `False` (`server.py:137`).
- **لا خطوة `signtool`/توقيع في أي workflow CI.** `packages/delta-updater/README.md:78` ينص: "No signing / Authenticode (design D-06: direction only, no implementation)".
- **الخلاصة: الإصدارات الحالية غير موقّعة؛ سلامة قناة الدلتا الوحيدة هي SHA-256، وفقط حيث يُثبَّت hash الـ manifest.**

### 5.5 الثغرات الموثقة في مسار التحديث (من التقارير السابقة، لم تُعاد اشتقاقها)

- **تخطّي hash صامت ما زال حيًا:** في `library.py:160` (نماذج Whisper الثلاثة، كلها `sha256: ""` في `library.json`، من Hugging Face) وفي **fallback الـ full-setup لـ Fonts/Thumbs** الذي ينزّل `Setup.exe` وينفذه `/VERYSILENT` **بلا hash وبلا توقيع إطلاقًا** (`qassimz-fonts/app/updater.py:199-225`؛ `qassimz-thumbs/app/updater.py:210-238`) — أعلى خطورة حية (F-01).
- **التحديث الذاتي لـ Hub يعمل عمليًا عبر الدلتا فقط بلا `delta_manifest_sha256` (TOFU)** — عنصر الكتالوج الحي `hub` بلا hash أصلًا.
- **بوابة `verified_source` للـ hot-patch موجودة على `origin/main` (`cc_updater.py:398`) لكنها لا تغطي core swap** (robocopy، بلا تحقق، بلا rollback). لا rollback في hot-patch/core-swap/full-installer — الدلتا فقط.
- **`sync_releases.py`:** فرع EXISTS فيه bug الـ stale-hash، و`refresh_catalog` لا يضبط hashes الخاصة بـ hub أبدًا (R-07، خارج نطاق الـ pilot).

---

## 6. الاتصال والتخزين والتفعيل

### 6.1 الاتصال

- **Supabase — Fonts فقط.** `apps/fonts/app/config.py:18-19`: `DEFAULT_CLOUD_URL = "https://zlxudjxdufbfnhdjxlod.supabase.co"`، `DEFAULT_CLOUD_KEY = "sb_publishable_almFyE_wbY9Rx70xklrpxw_ZYHxYBvH"` (مفتاح publishable مضمّن في التطبيق؛ التعليق يقول إنه آمن للمشاركة حسب نموذج Supabase). `supabase_sync.py` يستدعي `/auth/v1/signup` و`/auth/v1/token?grant_type=password` و`/auth/v1/token?grant_type=refresh_token` و`/auth/v1/logout` و`/rest/v1/fonts?...` و`/storage/v1/object/user-fonts/<user_id>/<sha256>.<ext>`. مسارات الخادم: `/api/sync` (مزامنة خطوط محلية) مقابل `/api/cloud/sync_up` (رفع سحابي)، إضافة إلى `/api/cloud/config|sign_in|sign_up|sign_out|fonts|upload|install|delete` (`apps/fonts/app/server.py:44-68`).
  - **إصلاح موثق (D-03):** `/api/sync` كان stub يرجع نجاحًا وهميًا (`{"ok": true, "uploaded": 0, "pending": 0}` بعد فحص تسجيل دخول فقط، بلا أي شبكة) مع شريط تقدم وهمي في الواجهة؛ أُصلح إلى 501 `sync_not_implemented` (commit `e767e34a` على main في Fonts؛ 134 اختبارًا ناجحًا). المزامنة الحقيقية موجودة لكنها كانت يتيمة: `POST /api/cloud/sync_up` بلا أي مستدعٍ من الواجهة؛ المسار العامل هو `CloudPanel.uploadAll` (رفع لكل خط مع تقدم حقيقي).
  - **حالة Supabase الحية (D-08 — ما زالت مفتوحة):** بريد تأكيد وصل 2026-11-28 08:43 EET؛ المالك يجب أن يؤكده بنفسه ويشغّل `supabase/schema.sql` في SQL Editor قبل أن يعمل تسجيل الدخول. **UNKNOWN:** هل طُبّق الـ schema؟ هل تأكيد البريد مفعّل؟ هل توجد صفوف/ملفات حية؟ هل المشروع متوقف مؤقتًا (الإيقاف بعد 7 أيام خمول في الخطة المجانية)؟ فحص حي أرجع HTTP 401 كما هو متوقع (Auth حي) ~00:30 EET، بلا بيانات اعتماد.
- **GitHub Releases كقناة تحديث:** `github.com/{repo}/releases/download/...` (manifest، qpkg، Setup.exe، Portable.zip)، و`raw.githubusercontent.com/{HUB_REPO}/main/catalog.json` لتحديث كتالوج Hub (`server.py:49`)، و`api.github.com` للـ dispatch/المزامنة.
- **مضيفون آخرون في الكود (دون node_modules):** `registry.npmjs.org` (lockfiles)، `raw.githubusercontent.com` (Arabic.isl، qpkg_packager)، `huggingface.co` (3 إشارات — الاستخدام الدقيق **غير موثق**)، `img.shields.io`، `opencollective.com`، `tidelift.com` (شارات/READMEs للاعتماديات). محاكاة الاختبارات تشير إلى `abc.supabase.co` و`other.supabase.co` و`evil.example` (اختبارات فقط).

### 6.2 قواعد البيانات والتخزين

- **لا SQLite في أي مكان** (صفر نتيجة). كل الحالة **ملفات JSON محلية** (+ Windows Registry لبدء تشغيل Hub وإلغاء تثبيته وتسجيل shell لـ Thumbs، وSupabase لسحابة Fonts).
- **Hub:** `%APPDATA%\QASSIMZ Hub\` (`server.py:77`) — `settings.json`، `library.json`، `cached_catalog.json`، `window.json`، `feature_flags.json`؛ مجلد التثبيت `{localappdata}\Programs\QASSIMZ Hub`.
- **Fonts:** `%LOCALAPPDATA%\QASSIMZ\FONTs\` (`paths.py:19-20`) — `settings.json`، `auth.json` (**جلسة مختومة بـ Windows DPAPI** عبر `auth_store.py`/`dpapi.py`، `CryptProtectData` عبر ctypes؛ "لا شيء حساس يُكتب كنص صريح أبدًا")، `font_cache.json`؛ إضافة إلى مجلدات خطوط النظام للتثبيت.
- **Thumbs:** `%LOCALAPPDATA%` أو XDG config (`paths.py:27-29`)؛ تسجيل COM DLL لكل مستخدم (HKCU، بلا UAC — `shell_registry.py`).
- **مخطط Supabase** (`supabase/schema.sql`، 4,106 بايت، blob `a004567f…` — مراجعة من الكود فقط): جدول واحد `public.fonts` (id uuid PK، user_id FK إلى `auth.users`، sha256، family، style، file_name، size_bytes، language_tag، license، storage_path، unique(user_id, sha256)، RLS "صفوفه فقط" ×4 سياسات) + bucket خاص `user-fonts` بسياسات مجلد لكل مستخدم. الفجوات: `storage_path` نص حر (لا CHECK يفرض بادئة `user_id/`)؛ لا حصص من جانب الخادم (32MB/1GB عميل فقط)؛ لا `updated_at`/إصدارات (last-write-wins)؛ رفع غير ذري (كائن يتيم إذا فشل إدراج الصف)؛ `LOGGER` معرّف في `supabase_sync.py:27` لكن **صفر استدعاء**؛ لا retry؛ لا مزامنة ثنائية الاتجاه.

### 6.3 التفعيل والترخيص

**لا يوجد.** بحث `license_key|activation|entitlement|activate(` عبر `apps/` + `packages/` لا يجد إلا `on_activate()` (callback قائمة tray، `apps/hub/app/main.py:57`) وتصنيف ترخيص الخطوط (`apps/fonts/tests/test_license.py`، `classify_license` → OFL وغيرها من جداول أسماء الخطوط). لا آلية مفتاح ترخيص أو تفعيل أو استحقاق. (ملفات LICENSE هي تراخيص مفتوحة المصدر عادية.)

---

## 7. خريطة الاعتماديات بين التطبيقات

### 7.1 المخطط

```text
                    GitHub Releases (قناة التوزيع الوحيدة)
                 /            |                \
        manifest+qpkg    Setup/Portable   catalog.json (raw.githubusercontent)
               /              |                \
   apps/hub (Launcher)  apps/fonts        apps/thumbs
   - delta_updater  - delta_updater   - delta_updater
   - catalog.json   - Supabase        - C# Shell COM
   - installer_     (auth/rest/      - C# Viewer
     runner           storage)
   - cc_updater     - DPAPI auth
   - detector       - fontTools
     (CEP/UXP)
        |                |                 |
        +---- packages/delta-updater (qassimz_delta 1.1.0, SHA 7bffe981…) ----+
        |                |                 |
        +---- tooling/ci gates (check_versions / check_package_sha / affected) ----+
                      (CI فقط — لا اعتماد تشغيلي)

   Hub كمشغّل: يثبّت/يحدّث/يشغّل كل عناصر الكتالوج الـ 14 عبر installer_runner +
   cc_updater + delta engine. التطبيقات الـ 11 خارج الـ monorepo (qdm، organizer،
   music، producer، study، captions، mogrt-maker، export، mogrt-hub، footage،
   vox-fx) موجودة كعناصر كتالوج + أيقونات فقط في Hub؛ كودها في مستودعاتها.
```

### 7.2 جدول الاعتماديات

| من → إلى | نوع الاعتماد | الدليل | ملاحظة للترحيل |
|---|---|---|---|
| Hub → `qassimz_delta` (الحزمة) | استيراد بايثون عبر shim + `pathex` في الـ spec | `cc_updater.py:331`، `installer_runner.py:857` | النقل المباشر إلى qcore-updater |
| Fonts → `qassimz_delta` | نفس النمط | `updater.py:126,174` | نفس النمط |
| Thumbs → `qassimz_delta` | نفس النمط | `updater.py:128,177` | نفس النمط |
| Hub → GitHub Releases + `catalog.json` | قناة التحديث + فهرس التطبيقات | `server.py:49`، `tools/sync_releases.py` | تُستبدل بـ qcore-updater + qcore-network |
| Fonts/Thumbs → GitHub Releases | تنزيل الـ manifest/qpkg/Setup | `updater.py` في كل منهما | نفس النمط |
| Fonts/Thumbs build → `qassimz-hub` الحي | تنزيل `qpkg_packager.py` وقت البناء | الـ workflows | **اعتماد بناء عبر مستودعات — يُزال في C++ (الأداة تصير جزءًا من qcore-updater)** |
| Fonts → Supabase | Auth + REST + Storage | `supabase_sync.py`، `config.py:18-19` | يُعاد تنفيذ العميل في C++ أو يُحفظ كجسر؛ العقد (REST) يبقى |
| Thumbs → C# Shell COM + Viewer | COM provider + WinForms viewer | `src/Shell/`، `src/Viewer/` | قرار معمار: نقل COM إلى C++ أو الإبقاء على C# كـ worker |
| Hub → Adobe CEP/UXP | كشف + تثبيت `.ccx` فقط | `detector.py`، `install_ccx()` | يبقى كشفًا؛ كود الإضافات نفسه في مستودعات CEP |
| Hub → التطبيقات الـ 14 (كتالوج) | تثبيت/تحديث/تشغيل/إلغاء | `installer_runner.py`، `catalog.json` | Hub الجديد يبقى المشغّل؛ العقد هو الكتالوج |
| CI (الكل) → `tooling/ci` | بوابات الإصدار/السلامة/التأثر | الـ workflows الأربعة | تُعاد كتابتها كـ C++ CI لاحقًا؛ المنطق قابل لإعادة الاستخدام كمواصفة |
| لا أحد → qdm/organizer/music/producer/study | **لا اعتماد تشغيلي** — كتالوج فقط | §4.7 | هذه التطبيقات تُرحَّل لاحقًا وبمعزل؛ لا تحجب Phase 1–9 |
| لا أحد → `qassimz-studio` | **لا اعتماد** — مشروع ملغى | MEMORY.md | خارج النطاق حتى يعيد المالك فتحه صراحة |

### 7.3 اعتماديات غير مباشرة موثقة

- **ادعاءات «feat(delta)» في producer/music/organizer غير صحيحة كوديًا:** commits بتاريخ 2026-11-27 23:33 تدّعي محرك دلتا، لكن لا يوجد `delta_updater.py`/`updater.py` فيها (Phase 0 §D.1؛ Gate 2). تصحيح الـ README/الكتالوج ما زال مفتوحًا.
- **`delta_updater.py` يوجد في 3 مستودعات فقط** (Hub/Thumbs/Fonts) — وهو أساس حكم "الحزمة المشتركة فعلًا مشتركة".
- **مزامنة الكتالوج:** `sync-packages.yml` (كل 6 ساعات) يعكس إصدارات hub الحي في `catalog.json`؛ عنصر `hub` نفسه قديم (2.0.1 مقابل 2.2.0) — الكتالوج ليس مصدر حقيقة للإصدارات.

---

## 8. النقل إلى C++ مقابل الاحتفاظ — التحليل

### 8.1 ما يجب نقله إلى C++ (حسب SPEC V2 + واقع الكود)

| الوظيفة الحالية | الوحدة المستهدفة (SPEC) | الأساس |
|---|---|---|
| `delta_updater.py` كاملًا (الخطة، الجلب، التحقق، الـ staging، التبديل الذري، الـ rollback) | **qcore-updater** | محرك مثبت ومختبَر (22/22)؛ سلوكه موثّق باختبارات تكافؤ يمكن ترجمتها إلى اختبارات C++ |
| صيغة QPKG + `qpkg_packager.py` (التعبئة + `verify`) | **qcore-updater** (أداة تعبئة) | الصيغة v1 موثقة ومستقرة؛ التعبئة تصير أداة C++ بدل سكربت بايثون يُنزَّل وقت البناء |
| تنزيل HTTP (Range، resume، retry/backoff، حدود نطاق) | **qcore-network** (WinHTTP أو libcurl بعد التحقق) | المنطق موجود في `delta_updater.py`؛ يحتاج إعادة تنفيذ أصلية |
| حالة JSON المحلية (settings، library، cache) + ترحيلها | **qcore-storage** (SQLite + معاملات + كتابات ذرية) | لا SQLite حاليًا؛ الترحيل يشمل تصميم مخطط + ترحيل بيانات من JSON |
| فحص الإصدارات + بوابات `check_versions.py` | **CI/أدوات C++** (منطق البوابة كمواصفة) | البوابة نفسها تبقى بايثون في CI قصير المدى؛ منطقها يوجّه أدوات الإصدار الأصلية |
| `verify_authenticode` + فحص التوقيع | **qcore-security** (WinVerifyTrust + Ed25519 للـ manifest) | التنفيذ الحالي متسامح ومعيب (§5.4)؛ يُعاد بناؤه fail-closed حسب D-06 |
| جلسة Fonts (DPAPI seal) + مزامنة Supabase | **qcore-security** (DPAPI/CNG) + عميل Supabase أصلي | العقد REST يبقى؛ العميل يُعاد تنفيذه أو يُجسَّر |
| كشف GPU (لا يوجد حاليًا) + WebView2 flags | **qcore-graphics** (DXGI enumeration + QueryVideoMemoryInfo) | لا كود كشف GPU في Hub إطلاقًا؛ يُبنى من الصفر على قياسات حقيقية (RX 580، §10.3) |
| عزل فك التشفير/الحزم/الإضافات | **Guardian + workers** (Job Objects، عمليات معزولة) | لا يوجد عزل عمليات حاليًا — كل شيء في عملية التطبيق |
| التشخيص (لا يوجد) | **qcore-diagnostics + qcore-logging + qcore-telemetry** | لا crash reporting ولا PDB pipeline ولا breadcrumbs منظمة حاليًا |
| COM thumbnail provider (C# حاليًا) | **qcore-media / worker أصلي** (قرار: نقل COM إلى C++ أو إبقاء C# كـ worker) | الـ provider نفسه C# net48 عامل؛ النقل إلى C++ اختياري معماريًا وليس إلزاميًا للسلامة |

### 8.2 ما يمكن الاحتفاظ به دون إعادة كتابة

| المكوّن | لماذا يُحتفظ به | الشرط |
|---|---|---|
| **واجهات React/TypeScript الثلاث** (Vite + Tailwind 4) | حديثة وعاملة؛ SPEC V2 تنص على الاحتفاظ بالواجهة الحالية داخل مضيف Win32 + WebView2 | تُستضاف كما هي؛ يُبنى جسر رسائل آمن (origin checks، CSP، allowlist) بدل خادم 127.0.0.1 + token |
| **مخطط QPKG v1 + `manifest.json`** | صيغة مستقرة ومثبتة؛ تغييرها يكسر كل الحزم المنشورة | يبقى العقد؛ يُعاد تنفيذ القارئ/الكاتب في C++ ضده |
| **مخطط Supabase (`schema.sql`) + عقد REST** | مراجَع ومصمم fail-closed (RLS) | يُطبَّق ويُتحقق حيًا أولًا (D-08)؛ العميل فقط يُعاد تنفيذه |
| **منطق `affected.py` / `check_versions.py` / `check_package_sha.py`** | بوابات مثبتة بتجارب حية A/B/C | تبقى في CI الحالي؛ تُترجم تدريجيًا إلى أدوات أصلية مع نضج المنصة |
| **Inno Setup + PyInstaller (قصير المدى)** | التغليف الحالي عامل وموثق | يُستبدل بتغليف أصلي في Phase 13 فقط؛ لا يُلمس قبلها |
| **كود إضافات CEP الست** (vox-fx، captions، footage، mogrt-hub، mogrt-maker، export) | يعمل داخل مضيفات Adobe؛ خارج نطاق المحرك | يُحفظ كما هو؛ الترحيل يمسّ الكشف/التثبيت فقط، لا الإضافات نفسها |
| **تطبيقات Python الحالية كلها** | قاعدة المستخدمين عليها؛ SPEC يمنع الحذف دون بديل موثّق + rollback | تبقى عاملة حتى إثبات نجاح كل بديل على حدة |

### 8.3 ما هو غير موجود أصلًا (فجوة بناء، لا ترحيل)

لا Guardian، لا IPC (عدا HTTP محلي + منفذ أحادي النسخة)، لا crash reporting، لا PDB/symbol store، لا telemetry منظمة، لا Job Objects، لا SQLite، لا FFmpeg، لا SBOM، لا fuzzing، لا ASan في CI، لا code signing. هذه تُبنى جديدة في Phases 1–8، لا تُنقل من كود قائم.

---

## 9. المخاطر

### 9.1 المخاطر الأمنية (مرتبة بالخطورة)

| # | الخطر | الدليل | الأثر |
|---|---|---|---|
| S-1 | **التحديثات غير موقّعة بالكامل** — لا توقيع manifest ولا Authenticode؛ `verify_authenticode` متسامح ولا عنصر كتالوج يطلب التوقيع | §5.4؛ gates report V-06/F-04 | تثبيت حزمة خبيثة يمر إذا اختُرق مصدرها؛ SPEC يجعل التوقيع إلزاميًا قبل أي توزيع |
| S-2 | **قناة الدلتا TOFU** — `manifest.json` بلا تثبيت hash في 12/14 عنصرًا؛ عنصر `hub` بلا hash | §5.3؛ gates V-17 | manifest متلاعَب به يوجّه كتابات عشوائية داخل مجلد التثبيت (الكود نفسه يوثّق الخطر في `fetch_manifest`) |
| S-3 | **Fallback الـ full-setup بلا hash وبلا توقيع** (Fonts/Thumbs) — تنزيل `Setup.exe` وتنفيذه `/VERYSILENT` | `updater.py:199-225` / `:210-238`؛ F-01 | تنفيذ كود غير متحقق منه؛ أعلى خطورة حية |
| S-4 | **تخطّي hash صامت** — نماذج Whisper الثلاثة `sha256: ""` من Hugging Face | `library.py:160` | تنزيل نماذج بلا تحقق |
| S-5 | **`publish-staged-packages.yml` استُخدم فعلًا** — أي push إلى `_pkg_staging*` كان ينشر executables كإصدارات رسمية مع `--clobber` وبلا موافقة، ثم يحذف الفرع (يمحو الدليل) | Gate 3/4 §6؛ md5 `6537687c…`؛ شُغّل 3 مرات 26 نوفمبر | مسار نشر تلقائي خطير؛ حالة الحذف من الأصل `qassimz-hub` **غير مؤكدة** |
| S-6 | **النشر التلقائي الثاني** — `build.yml` الأصلي ينشر release عامًا (`make_latest: true`) عند أي رفع لـ `VERSION` على main | gates V-11؛ Gate 3/4 §6.3 | نشر غير مقصود؛ في الـ pilot الخطوات معلّقة — لكن الأصل ما زال يحملها |
| S-7 | **Supabase: المفتاح Publishable مضمّن + إعدادات Auth هي الدفاع الوحيد** ضد تسجيلات وهمية؛ `storage_path` نص حر؛ لا حصص خادم؛ رفع غير ذري | §6.1؛ Gate 5/7 §3 | تسجيلات وهمية/ملفات يتيمة إن كانت إعدادات Auth ضعيفة؛ الحالة الحية **UNKNOWN** (D-08) |
| S-8 | **اعتماد بناء عبر مستودعات** — Fonts/Thumbs ينزّلان `qpkg_packager.py` من مستودع hub الحي وقت البناء، بلا تثبيت hash | §4.2 | اختراق أو تغيير في hub الحي يسمّم بناء Fonts/Thumbs |
| S-9 | **سلسلة إمداد غير مثبّتة** — `requirements.txt` عائمة بلا lockfile؛ `npm install` لا `npm ci` في CI الأصلي؛ `Arabic.isl` بلا hash؛ لا Actions مثبّتة بـ SHA؛ لا Dependabot/CodeQL | Phase 0 §I.3 | بناء غير قابل لإعادة الإنتاج؛ اعتماديات تنزلق بصمت |
| S-10 | **نطاق OAuth واسع لطرف ثالث** — Instinct يحمل `REPO` الكامل (قراءة+كتابة على كل المستودعات الخاصة) منذ 2026-11-23 + وصول لبيانات Google | Gate 6 §6 | وصول أوسع مما طلبته أي أداة؛ قرار المالك معلّق |
| S-11 | **لا حماية فروع موثقة + لا قائمة متعاونين موثقة** (D-10) | Gate 3/4 U-01 | main بلا حماية مؤكدة؛ الكتابة غير محصورة مؤكدًا |
| S-12 | **تنبيهات حساب ثانوي 2026-11-23 غير مؤكدة** (Galaxy A17 + Authenticator على `ahmedqassimvc@gmail.com`) | gates U-11 | وصول غير مصرّح محتمل لم يُحسم |

### 9.2 المخاطر التقنية

| # | الخطر | الدليل |
|---|---|---|
| T-1 | **لا يوجد عزل عمليات إطلاقًا** — فك التشفير وتحليل الحزم والإضافات تعمل داخل عملية التطبيق (SPEC يمنع هذا صراحة) | §4.1؛ لا Job Objects ولا workers |
| T-2 | **لا rollback في hot-patch / core-swap / full-installer** — الدلتا فقط لها rollback | §5.5 |
| T-3 | **لا crash reporting ولا PDB pipeline** — أي عطل في الإنتاج بلا تشخيص | §8.3 |
| T-4 | **كتالوج قديم** — عنصر `hub` 2.0.1 مقابل الكود 2.2.0؛ `refresh_catalog` لا يضبط hashes الخاصة بـ hub؛ bug الـ stale-hash في فرع EXISTS | §5.5؛ §7.3 |
| T-5 | **انجراف الإصدارات متكرر تاريخيًا** — Hub وحده كان يحمل 5 إصدارات مختلفة في 5 ملفات؛ انجراف lockfile كسر `npm ci` سابقًا | Phase 0 §A؛ Gate 2 |
| T-6 | **اختبارات E2E متقلبة** (theater + splash) — سباق توقيت في Actions؛ تُخفي انحدارات حقيقية محتملة | §4.4 |
| T-7 | **الأصل `qassimz-hub` تقدّم بعد الـ pilot** (آخر commit `37e8ff1`، 2026-11-29 03:12 UTC — مزامنة كتالوج) — الـ monorepo والـ originals ينحرفان بصمت إن لم تُزامَن الاستيرادات | §3.1 |
| T-8 | **بيانات اختبار مقابل بيانات حية ملتبسة** — كتالوج الـ pilot بيانات اختبار فقط، لكنه يحمل نفس الاسم والبنية؛ خطر مزامنة خاطئة | §5.3 |
| T-9 | **قيود التحقق** — Linux بلا MSVC؛ بناء C++ يُتحقق فقط عبر Actions أو جهاز المالك؛ اختبارات الأجهزة (GPU، DPI، Shell) تحتاج جهازًا حقيقيًا | قرار المالك (5) |
| T-10 | **أهلية مزود التوقيع غير مؤكدة** — SignPath Foundation يستبعد الكود الاحتكاري؛ لا افتراض لأهلية مطور فردي في بلد معين لخدمة توقيع سحابي | SPEC §Signing؛ Playbook §18 |
| T-11 | **تقنيات لم تُحسم بعد** — Sentry Native 1.0 (حالة الـ tag الفعلية)، دعم TSan على ويندوز (غير مدعوم أصلًا)، بديل vcpkg x-gha (أُزيل) | Playbook §18 |
| T-12 | **فشل بناء VOX FX v2.4.0 غير مشخص** (تشغيلان فشلا في 23 ثانية، commit `d67d704`، 2026-11-26) — لا يوجد `.exe` لـ v2.4.0 | MEMORY.md |
| T-13 | **بقايا محذوفات** — أيقونات GlassTube في كتالوج Hub؛ `docs/IMPORT.md` غير مكتمل ("PARTIAL — paused mid-Phase 1") | §4.7 |

---

## 10. المكونات القابلة لإعادة الاستخدام (من المشروع الحالي)

مرتبة حسب قيمة إعادة الاستخدام للمنصة الأصلية:

| # | المكوّن | المصدر | كيف يُعاد استخدامه |
|---|---|---|---|
| R-1 | **محرك الدلتا `delta_updater.py`** | `packages/delta-updater/` (SHA `7bffe981…`) | **المواصفة السلوكية والمرجع لـ qcore-updater.** منطق الخطة/الجلب/التحقق/التبديل الذري/الـ rollback يُترجم إلى C++؛ اختبارات التكافؤ 22/22 تصير اختبارات قبول للنسخة الأصلية |
| R-2 | **صيغة QPKG + `qpkg_packager.py` + `verify`** | `apps/hub/tools/qpkg_packager.py` | عقد الصيغة v1 يبقى؛ القارئ/الكاتب/المدقق يُعاد تنفيذها في C++؛ أداة التعبئة تصير جزءًا من qcore-updater بدل سكربت يُنزَّل وقت البناء |
| R-3 | **مخطط `catalog.json` + `sync_releases.py`** | `apps/hub/catalog.json`، `tools/sync_releases.py` | مخطط الفهرس + منطق المزامنة أساس لقناة التوزيع الأصلية (مع إصلاح bug الـ stale-hash وإضافة تثبيت الـ hashes) |
| R-4 | **اختبارات التكافؤ (22 اختبارًا)** | `packages/delta-updater/tests/test_equivalence.py` | مجموعة قبول جاهزة للمنفذ الأصلي: خطة، تقليم، تحقق، rollback، تطبيع CRLF |
| R-5 | **بوابات CI الثلاث** | `tooling/ci/` | منطق فحص الإصدارات/السلامة/التأثر كمواصفة لأدوات الحوكمة الأصلية؛ تبقى عاملة في CI الحالي أثناء الانتقال |
| R-6 | **تصميم CI الـ affected-only** | `.github/workflows/` + تجارب A/B/C المثبتة | نموذج CI للـ monorepo الأصلي (paths + gates)؛ يُنقل كما هو إلى `qassimz-core` |
| R-7 | **واجهات React/TypeScript الثلاث** | `apps/*/frontend/` | تُستضاف في مضيف Win32 + WebView2 دون إعادة كتابة (SPEC) |
| R-8 | **مخطط Supabase + عقد REST** | `apps/fonts/supabase/schema.sql` | أساس طبقة السحابة الأصلية بعد التحقق الحي (D-08) |
| R-9 | **نمط DPAPI لختم الجلسات** | `apps/fonts/app/auth_store.py` / `dpapi.py` | نمط التخزين الآمن للأسرار يُعاد تنفيذه في qcore-security (CNG/DPAPI) |
| R-10 | **COM provider الخاص بـ Thumbs (C#)** | `apps/thumbs/src/Shell/` | مرجع سلوكي لـ provider الأصلي (سواء نُقل إلى C++ أو بقي C# كـ worker) |
| R-11 | **منطق `installer_runner.py` / `verify_authenticode`** | `apps/hub/app/` | مرجع سلبي/إيجابي: يوضح ما يجب إصلاحه (fail-closed، فحص إلغاء، تغطية كل المسارات) لا ما يُنسخ حرفيًا |
| R-12 | **قياسات GPU الحقيقية للمالك** | تقرير `ui0-gpu-report.json` (RX 580، 4GB VRAM، WebGL2/WebGPU، 1600×900 @ 96 DPI، WebView2 158.0.4370.45) | خط الأساس للأجهزة لـ qcore-graphics والاختبارات — أرقام مقاسة لا مفترضة |

---

## 11. الفجوات مقابل SPEC V2

| مجال SPEC | الحالة الحالية | الفجوة |
|---|---|---|
| محرك C++20 (17 وحدة qcore-*) | صفر C++ | **كل الوحدات تُبنى من الصفر** (عدا منطق الدلتا كمواصفة) |
| CMake + Ninja + vcpkg Manifest | لا يوجد | يُبنى في Phase 1 |
| Guardian مستقل + Job Objects | لا يوجد | يُبنى في Phase 5 |
| Workers معزولة (media/package/plugin/thumbnail) | لا يوجد عزل | تُبنى في Phases 5–8 |
| Crash reporting + PDB pipeline | لا يوجد | يُبنى في Phase 2 |
| توقيع (Ed25519 للـ manifest + Authenticode) | اتجاه معتمد فقط (D-06)، صفر تنفيذ | يُبنى في Phase 7 |
| SQLite + معاملات + كتابات ذرية | JSON فقط، لا SQLite | يُبنى في Phase 6 (+ ترحيل بيانات) |
| FFmpeg / WIC / DirectWrite | لا FFmpeg؛ DirectWrite غير مستخدم مباشرة | يُبنى في Phase 8 (مع تراخيص) |
| Win32 + WebView2 host | pywebview فوق HTTP محلي | يُبنى في Phase 9؛ الواجهات تُعاد استخدامها |
| IPC (Named Pipes + DACL) | HTTP محلي + منفذ أحادي النسخة فقط | يُبنى في Phase 5 |
| Telemetry (OTel) + SBOM | لا يوجد | يُبنى في Phase 2/13 |
| Fuzzing + ASan + AppVerifier في CI | لا يوجد | يُبنى في Phases 1–2 و12 |
| حماية الفروع + أذونات دنيا + actions مثبّتة | غير موثقة/غير مفعّلة | تُبنى في Phase 1 |
| ترحيل التطبيقات | لم يبدأ؛ Python عامل | Phases 10–11 (بعد إثبات كل بديل) |

**الخلاصة:** الفجوة ليست في تطبيق واحد — إنها غياب المنصة كلها. وهذا متوقع ومقصود في SPEC: الـ Phase 00 وُجدت لتثبيت هذه الحقيقة قبل أي كود.

---

## 12. خطة التنفيذ المقترحة + ترتيب بناء المكونات (المراحل 1–13، V2.1)

هذه خطة **مقترحة** — لا تبدأ أي مرحلة إلا بتعليمات المالك. كل مرحلة تنتهي ببوابة خروج + تقرير بنتائج فعلية.

| المرحلة | الهدف | المكونات (بالترتيب) | بوابة الخروج |
|---|---|---|---|
| **1 — Build foundation** | بيئة بناء موثقة قابلة لإعادة الإنتاج | CMake + Ninja + presets؛ vcpkg manifest بـ baseline مثبّت + cache مدعوم (لا x-gha)؛ CI ويندوز (configure/build/test) بأذونات دنيا وactions مثبّتة؛ `qcore-base` **الحقيقي الأول**: نموذج error/result + أنواع + مسارات + إصدارات — مع اختبارات GoogleTest خضراء في CI | بناء نظيف من بيئة نظيفة + PR checks خضراء؛ لا مكتبات فارغة |
| **2 — Diagnostics foundation** | رؤية الأعطال قبل وقوعها | `qcore-logging` (structured، async، rotation، breadcrumbs، redaction)؛ اختيار crash backend واحد بعد POC حقيقي (Sentry Native vs Crashpad — مع التحقق من حالة Sentry 1.0)؛ PDB pipeline + symbol store محمي؛ ASan config في CI | crash test متعمد يُحلَّل برموز مطابقة لـ Build ID |
| **3 — Core foundation + memory** | الأساس المشترك | `qcore-platform` (Win32/COM helpers)؛ `qcore-memory` (مراقبة RAM/working-set، موازنات cache، ضغط الذاكرة)؛ `qcore-concurrency` (queues محدودة، backpressure، ترتيب locks موثق) | اختبارات وحدة + API docs + إدارة موارد موثقة |
| **4 — Runtime/concurrency** | تنفيذ آمن للمهام الطويلة | `qcore-runtime` (thread pool، scheduler، cancellation، timeouts، إيقاف منظم) | اختبارات إلغاء/مهلة/إيقاف خضراء |
| **5 — IPC + Guardian** | العزل والاسترداد | `qcore-ipc` (Named Pipes + DACL + رسائل مُصدَرة)؛ Guardian (process-manager، watchdog، health-monitor، recovery-manager) + Job Objects بعد التحقق من سلوك nested jobs | اختبارات فشل worker/Hub دون سقوط بقية التطبيقات |
| **6 — Storage + networking** | البيانات والتنزيل | `qcore-storage` (SQLite + معاملات + ترحيل من JSON)؛ `qcore-network` (WinHTTP أو libcurl بعد التحقق — Range/resume/retry) | اختبارات انقطاع + قرص ممتلئ + resume |
| **7 — Security + updater** | الثقة قبل التوزيع | `qcore-security` (DPAPI/CNG، تحقق توقيع fail-closed)؛ `qcore-updater` (ترجمة محرك الدلتا + QPKG + توقيع manifest Ed25519 + rollback + anti-rollback)؛ اختيار مزود Authenticode بعد التحقق من الأهلية | توقيع/hash غير صالح يُرفض؛ rollback موثّق |
| **8 — Graphics + media** | GPU والوسائط المعزولة | `qcore-graphics` (DXGI enumeration + QueryVideoMemoryInfo + DRED)؛ `qcore-media` (FFmpeg C API + WIC/DirectWrite — بعد مراجعة التراخيص) + media-worker معزول | عزل أعطال GPU/الوسائط + اختبارات ضغط |
| **9 — Win32/WebView2 host** | الواجهة الأصلية | `qcore-ui` (Win32 host + WebView2 lifecycle + DPI + جسر رسائل آمن)؛ إعادة استخدام واجهات React الحالية | استرداد ProcessFailed + اختبارات DPI/شاشات |
| **10 — Hub migration** | أول تطبيق ينتقل | Hub على المحرك الجديد (host + IPC + updater + diagnostics bridge)؛ مقارنة مخرجات قديم/جديد؛ safe mode | تطابق الوظائف والبيانات + استقرار WebView lifecycle |
| **11 — App migrations** | تطبيق واحد في كل مرة | الترتيب المقترح: **Fonts** (Supabase + storage ناضجان) ← **Thumbs** (COM + worker معزول) ← **QDM** (network + storage) ← **Organizer** (storage) ← **Music/Producer** (media workers) ← **Study وبقية الأدوات** ← **إضافات CEP الست** (كشف/تثبيت فقط — الإضافات نفسها لا تُعاد كتابتها) | تكافؤ ميزات + اختبارات استرجاع وأداء لكل تطبيق؛ البديل القديم يبقى حتى الاجتياز |
| **12 — QA / security / soak** | الإثبات قبل الإنتاج | Fuzzing (QPKG/JSON/IPC/metadata)، اختبارات أمان، اختبارات استرداد، اختبارات soak، حقن أعطال (شبكة/قرص/طاقة/نوم/DPI) | كل الاختبارات الحرجة خضراء؛ لا ادعاءات بلا قياس |
| **13 — Production packaging, signing, staged rollout** | التوزيع الآمن | تغليف أصلي، SBOM (SPDX/CycloneDX)، توقيع متحقق، canary ← beta ← stable مع halt gate | توقيع متحقق + rollout/halt gate فعّال |

**ملاحظات على الترتيب:**
- ترتيب Phase 11 المقترح يقدّم Fonts وThumbs (الأكثر نضجًا في الـ monorepo ولهما اختبارات) على QDM/Organizer/Music/Producer (خارج الـ monorepo ولم تُفحص بعمق بعد — يحتاج كل منها baseline سلوكي قبل ترحيله).
- `qassimz-studio` (Rust) **خارج الترتيب** حتى يعيد المالك فتحه صراحة (ملغى 2026-11-26).
- لا يُبنى أي مكوّن فارغ "لاستكمال الشكل": كل مكوّن في الجدول أعلاه له وظيفة حقيقية + اختبارات في مرحلته.

---

## 13. التوصيات الهندسية

1. **ابدأ بـ qcore-updater كأول ترجمة جوهرية (Phase 7)، لكن ابنِ أساسه في Phase 1–2** — محرك الدلتا هو الأصل الوحيد المثبت سلوكيًا؛ لا تعيد اختراعه، ترجمه ضد اختبارات التكافؤ الـ 22.
2. **أغلق S-1/S-2/S-3 قبل أي توزيع إنتاجي** — التوقيع (Ed25519 للـ manifest) + تثبيت hash لكل عنصر كتالوج + إصلاح fallback الـ full-setup. لا يوجد "توزيع آمن" قبلها.
3. **احذف `publish-staged-packages.yml` من الأصل `qassimz-hub` بعد التحقق، أو وثّق تعطيله** — الخطر التاريخي موثق؛ لا تتركه معلّقًا على "عطّلناه".
4. **أوقف تنزيل `qpkg_packager.py` وقت البناء** — ضمّن الأداة في المستودع (أو في qcore-updater) مع تثبيت hash؛ الاعتماد الحالي عبر مستودعات ثغرة إمداد.
5. **ثبّت كل الاعتماديات** — lockfiles لـ Python وnpm، وactions مثبّتة بـ SHA، وDependabot/CodeQL. البناء الحالي غير قابل لإعادة الإنتاج بدقة.
6. **احسم D-08 (Supabase) مبكرًا** — لا تُصمّم عميل C++ على مخطط لم يُطبَّق حيًا ولم يُختبر end-to-end.
7. **لا تنقل COM الخاص بـ Thumbs إلى C++ إلا بقرار صريح** — الـ C# net48 عامل؛ النقل تكلفة بلا فائدة سلامة مباشرة. القرار المعماري يُتخذ في Phase 8، لا الآن.
8. **استخدم اختبارات E2E المتقلبة كإشارة إنذار مبكر** — أصلح سباق التوقيت (theater/splash) أو اعزل تلك الاختبارات؛ التقلب يخفي انحدارات.
9. **وثّق خط الأساس للأداء قبل أي ادعاء تحسين** — لا يوجد `PERFORMANCE_BASELINE.md` (الملف التاسع في SPEC)؛ قِس زمن البدء والذاكرة وحجم الحزم للنسخ الحالية أولًا في Phase 1.
10. **حافظ على قاعدة "القديم يبقى عاملًا" حرفيًا** — كل ترحيل تطبيق يحتاج baseline سلوكي + اختبار تكافؤ + خطة rollback قبل حذف سطر واحد من القديم.
11. **عالج Instinct OAuth ونطاقه الواسع** — قرار مالك معلّق منذ 2026-11-23؛ راجعه قبل منح أي وصول إضافي.
12. **لا تفترض أهلية التوقيع** — تحقق من مزود Authenticode (بلد المطور، نوع المشروع، حيازة المفتاح، السعر) قبل الالتزام بخطة Phase 13.

---

## 14. الأسئلة المفتوحة والمجهولات (UNKNOWN)

| # | السؤال / المجهول | ما يلزم لحسمه | الأولوية |
|---|---|---|---|
| U-1 | هل طُبّق `supabase/schema.sql` حيًا؟ هل تأكيد البريد مفعّل؟ هل توجد صفوف/ملفات؟ هل المشروع متوقف؟ (D-08) | وصول المالك إلى لوحة Supabase + اختبار end-to-end | عالية — قبل تصميم عميل C++ |
| U-2 | هل حُذف `publish-staged-packages.yml` من الأصل `qassimz-hub`؟ | فحص `.github/workflows/` في `qassimz-hub` على main | عالية — أمني |
| U-3 | حماية فروع main + قائمة من يملك حق الكتابة (D-10) | فحص إعدادات كل مستودع | عالية — أمني |
| U-4 | تنبيهات الحساب الثانوي 2026-11-23 (Galaxy A17 + Authenticator) — هل هي المالك؟ | تأكيد المالك | عالية — أمني |
| U-5 | سبب فشل بناء VOX FX v2.4.0 (تشغيلان في 23 ثانية، `d67d704`) | قراءة سجل Actions (الأذونات اتسعت الآن — إعادة الفحص ممكنة) | متوسطة |
| U-6 | هل تشترك Fonts/Thumbs/Organizer في سبب فشل CI المبكر مع Hub؟ | قراءة سجلات تشغيلاتها | متوسطة |
| U-7 | حالة Sentry Native 1.0 الفعلية (tag/release) + توافق WER | فحص المستودع والإصدار وقت Phase 2 | متوسطة — Phase 2 |
| U-8 | أهلية مزود Authenticode لمطور فردي + الأسعار + حيازة المفتاح | التحقق من المزودين وقت Phase 7/13 | متوسطة — Phase 7 |
| U-9 | منفذ خادم Thumbs المحلي | قراءة `apps/thumbs/app/server.py` | منخفضة |
| U-10 | الاستخدام الدقيق لـ `huggingface.co` (3 إشارات) | قراءة السياق في الكود | منخفضة |
| U-11 | قيمة `APP_ID` في Thumbs + سطر AppId في `setup.iss` الخاص بها | قراءة الملفين | منخفضة |
| U-12 | هل كل ملف في النسخة المحلية مطابق للريموت؟ (قورنت 9 ملفات فقط) | مزامنة محلية كاملة ثم مقارنة | منخفضة |
| U-13 | هل يعمل التحديث الذاتي لـ Hub فعليًا على ويندوز حي؟ | ملاحظة تشغيلية على جهاز المالك | متوسطة — Phase 10 |
| U-14 | تراخيص FFmpeg/Qt الفعلية + build flags قبل التوزيع | مراجعة وقت Phase 8 | متوسطة — Phase 8 |
| U-15 | أين تعيش مخرجات Phase 00 داخل `qassimz-core`؟ | **حُسم بقرار المالك 2026-11-29: التقرير يعيش في `docs/QASSIMZ_MASTER_AUDIT.md` داخل `qassimz-core`؛ نُسخة محلية بـ `git init`، ولا `push` دون موافقة صريحة.** | مغلق |

---

## 15. فهرس الأدلة والمصادر

- **MASTER SPEC V2:** `~/workspace/user/files/QASSIMZ_Core_Master_Prompt_Copy.txt` (V2.1)؛ `~/workspace/user/files/QASSIMZ_Core_Engineering_Playbook_and_Master_Prompt_FINAL.docx` (Playbook v2.0، §21 = نفس البرومبت).
- **التقارير السابقة:** `~/workspace/qassimz-phase-0-audit-2026-11-28.md`؛ `~/workspace/qassimz-ui-0-audit-2026-11-28.md`؛ `~/workspace/qassimz-gates-decision-report-2026-11-29.md`؛ `qassimz-gate1-ci-findings.md`؛ `qassimz-gate2-baseline-delta-findings.md`؛ `qassimz-gate34-update-publish-findings.md`؛ `qassimz-gate57-fonts-supabase-findings.md`؛ `qassimz-gate6-github-access-findings.md`؛ `qassimz-monorepo-pilot-design-2026-11-29.md`؛ `qassimz-handover-to-agent-2026-11-29.md`؛ `qassimz-monorepo-phase5-plan-2026-11-29.md`؛ `qassimz-monorepo-phase6-plan-2026-11-29.md`.
- **الذاكرة:** `~/MEMORY.md` (أقسام QASSIMZ Core والـ monorepo والقرارات D-01…D-10).
- **الريموت (GitHub connector):** `qassimz-monorepo` main `12871e42`؛ جرد 18 مستودعًا 2026-11-29 ~05:36–05:38 EET؛ `qassimz-core` أُنشئ 2026-11-29 03:36:13Z (فارغ).
- **تقرير GPU الحقيقي:** `~/workspace/user/files/ui0-gpu-report.json` (Radeon RX 580، 4 GB VRAM، WebGL2/WebGPU، 1600×900 @ 96 DPI، WebView2 158.0.4370.45).
- **تشغيلات CI المشار إليها:** Build Hub #42 (46202214061)؛ Build Hub #10 (46216382909)؛ Test Delta Updater #2 (46211993551)؛ Phase 5 A/B/C: 46214414328 / 46214414348 / 46214414378 / 46214414340 / 46214677225.

---

*نهاية التقرير — Phase 00 (مسودة). لا ينتقل العمل إلى Phase 1 إلا بتعليمات المالك الصريحة، ولا يُدفع أي شيء إلى GitHub دون موافقته على كل خطوة.*
