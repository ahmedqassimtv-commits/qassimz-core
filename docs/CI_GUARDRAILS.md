# CI Guardrails — قواعد تشغيلية ملزمة

اعتمدت 2026-11-30. ملزمة لكل المراحل القادمة بدءًا من **Phase 04** وما بعدها،
ولكل مطور أو أداة تعمل على هذا المشروع. أي استثناء من هذه القواعد يحتاج
موافقة صريحة من مالك المشروع على تلك الحالة بعينها — لا استثناءات ضمنية.

## 1. بوابة `clang-tidy` محلية قبل أي دفع

قبل طلب الإذن بالدفع، شغّل `clang-tidy` محليًا — بنفس ملف `.clang-tidy`
الخاص بالمشروع ومع `-warnings-as-errors` — على كل الملفات المستقلة عن
المنصة:

- `detail/*.hpp`،
- `src/*.cpp` غير الخاصة بويندوز،
- وجميع ملفات `tests/*.cpp`.

لا يُسمح بالدفع إلا بصفر تحذيرات محليًا. الملفات الخاصة بويندوز التي لا
تُترجم على لينكس تخضع للمراجعة الجافة في §3، وليست معفاة من البوابة —
هي فقط تُراجَع بوسيلة أخرى.

البوابة تغطي وحدة جديدة كاملةً: كل `src/*.cpp` و`tests/*.cpp` و`detail/*.hpp`
التابعة لها، لا الملفات التي تغيّرت أسماؤها فقط. وهي نفس البوابة التي يفرضها
CI في `static-analysis (clang-tidy)` بنفس `.clang-tidy` و`-warnings-as-errors`
(بـ LLVM 22.1.8 المثبّت، §12)،
فلا يوجد تحذير متروك للـ CI كي يجده. وتأكّد أن `clang-tidy` نفسه على `PATH`
قبل أن تعتمد على البوابة: أداة مثبّتة خارج `PATH` ليست بوابة.
(درس 2026-12-10: أربعة عشر خطأ `bugprone-unchecked-optional-access` في
`qcore-video` مرّت محليًا لأن `~/.local/bin` لم يكن على `PATH`، وأوقفها CI.)

## 2. قائمة المنع الثابتة (Zero-Surprise Rules)

هذه أخطاء تكرر ظهورها في تشغيلات CI سابقة. ممنوعة منعًا باتًا في أي كود
جديد أو معدل:

- **منع المعاملات المتجاورة القابلة للتبديل**
  (`bugprone-easily-swappable-parameters`): استخدم `struct` مسمّى،
  أو أرجع `std::optional<T>`.
- **منع `opt->` و`opt.value()` في الاختبارات**
  (`bugprone-unchecked-optional-access`): `ASSERT_TRUE(opt.has_value())`
  ثم `opt.value()` **لا يكفي** — الأداة لا ترى عبر الـ macro، وتُبلّغ عن
  `opt.value()` كخطأ. اقرأ الاختياري عبر دالة مساعدة واحدة تُرجع القيمة أو
  تستدعي `ADD_FAILURE()` وتعود مبكرًا (مثال العقد: `required()` في
  `engine/qcore-video/tests/test_video_scheduler.cpp`)، ولا تستخدم
  `NOLINT` ولا تكتم التحذير.
- **منع هروب الاستثناءات و`catch` الفارغة**: أي تسجيل داخل `noexcept`
  أو destructor أو COM/Win32 callback يمر عبر `log_best_effort_noexcept`.
- **منع النسخ غير الضروري و`const` الخاطئ**: مرّر `const T&` للمعاملات
  غير المنقولة، واستخدم `constexpr std::string_view` للثوابت الساكنة،
  ولا تضع `const` على `qcore::result<T>` قبل
  `std::move(...).take_value()`.
  (الدرس: تشغيل #32 فشل بالخطأ C2662 لأن `created` أُعلن `const` ثم
  نُقل منه عبر `take_value()` ذي المؤهل `&&`.)
- **الرفض بلا أثر (`refusal is a no-op`)**: كل عملية يمكن أن ترفض تترك الكائن
  كما كان بالضبط، وكل فحص يمكن أن يرفض يُنفّذ قبل أي تعديل. القاعدة كاملة مع
  مثالين من `qcore-video` في `docs/ENGINE_API.md` §2. سؤال المراجعة، بالحرف:
  "for every path that returns an error, what has changed by then?" — إن كان
  الجواب أي شيء، فمكان الفحص أبكر.
- **دعم المسارات العربية دائمًا** عبر Win32 Wide APIs
  (`GetEnvironmentVariableW` وما شابهها) وليس `std::getenv`.

## 3. مراجعة جافة إلزامية لملفات Win32 قبل الدفع

لكل ملف لا يُترجم على لينكس (مثل `window.cpp` و`webview.cpp` و`host.cpp`
و`main.cpp` في تطبيق المضيف)، راجعه يدويًا قبل الدفع ضد:

- `/W4 /permissive- /analyze`،
- و`clang-tidy`.

واذكر في ملخص المراجعة صراحةً أن بوابة `clang-tidy` المحلية والمراجعة
الجافة لملفات Win32 قد اكتملتا. غياب هذا السطر في الملخص يعني أن
المراجعة لم تتم — لا يُقبل الدفع بدونه.

## 4. قواعد قابلية النقل بين MSVC STL وLLVM clang-tidy ‏(MSVC STL + LLVM clang-tidy Portability Rules)‏

أُضيفت بعد تشغيل CI رقم #37 (2026-11-30): خطوة `Build with clang-tidy`
على ويندوز أظهرت 3 أخطاء فقط — كلها فروق بين لينكس وويندوز لم يكشفها
`clang-tidy 18` المحلي، وكشفها `clang-tidy 22.1.8` مع MSVC STL. هذه
القواعد تمنع تكرار هذا النوع من الأخطاء، وتُطبَّق كمراجعة إلزامية قبل
أي دفع قادم:

- **قاعدة `noexcept`**: يُمنع وسم أي دالة بـ `noexcept` إذا كانت
  تُنشئ `std::string` أو تستدعي `reserve` / `push_back` أو أي تخصيص
  ذاكرة على الـ Heap — لأن MSVC STL قد يخصّص (ويُرمي) حيث لا يفعل
  ذلك libstdc++ بالضرورة. الحل: استخدم Transparent Lookup بـ
  `std::string_view` (مع `std::less<>` كمقارن شفاف للـ `map`)، أو
  أزل `noexcept`.
  (الدرس: `router::has_handler` كانت تبني `std::string(type)` داخل
  `find`، و`channel::fail_pending` كانت تستدعي
  `ids.reserve(pending_.size())` — كلاهما `noexcept`.)
- **قاعدة تفريغ الحاويات العقدية داخل `noexcept`**: نقل حاوية عقدية
  (`std::map` / `std::set`) بـ `std::move` أو `swap` **ليس** بديلًا
  آمنًا عن التخصيص — ففي MSVC STL يُخصَّص عقدة الحارس (sentinel)
  عند إنشاء الـ `map` بالنقل **وعند إنشائها فارغةً أيضًا**، فيُرمى
  الاستثناء داخل `noexcept` نفسه. الحل الوحيد لتفريغها دون تخصيص
  هو `extract()` عقدةً عقدةً (لا يخصّص، و`noexcept` حسب المعيار)،
  مع حلقة محدودة بعدد العناصر الموجودة عند الدخول ودون الاحتفاظ
  بأي مكرِّر (iterator) عبر استدعاء ردّ (callback) قد يعيد الدخول.
  أما حاويات التسلسل (`std::vector`) فنقلها آمن — إنه تبديل
  مؤشرات فقط.
  (الدرس: تشغيل CI رقم #38 (2026-11-30) — إصلاح التشغيل #37 نفسه
  `std::map pending = std::move(pending_)` داخل `fail_pending`
  فشل في `channel.cpp:524` بخطأ `bugprone-exception-escape` واحد،
  لأن منشئ النقل لـ `map` في MSVC STL يستدعي
  `_Alloc_sentinel_and_proxy`. الـ `clang-tidy 18` المحلي مع
  libstdc++ لا يكشف هذا إطلاقًا — نقل الـ `map` عندهم لا يخصّص —
  و`clang-tidy 22.1.8` مع MSVC STL هو الحكم النهائي في هذه
  الحالات.)
- **قاعدة المعاملات بالقيمة**: أي معامل غير بدائي (`std::string`،
  `std::vector`، `std::function`) يُمرَّر بالقيمة يجب نقله صراحةً
  عبر `std::move` في **جميع** المسارات التي يصل إليها؛ وإلا يُمرَّر
  كـ `const T&` أو `std::string_view`. معامل بالقيمة يُستخدم كمرجع
  ثابت فقط هو نسخة بلا داعٍ (`performance-unnecessary-value-param`).
  (الدرس: `router::register_handler(std::string type)` كان ينسخ النوع
  عند كل `emplace` دون نقله أبدًا.)
- **قاعدة MSVC `/W4`**: تجنّب التحويل الضمني المُضيِّق بين `size_t`
  و`uint32_t` / `int` — استخدم `static_cast` بعد التحقق من الحدود —
  واستورد كل الـ Headers القياسية صراحةً (لا تعتمد على تضمينها
  عرضًا عبر هيدر آخر).

## 5. قاعدة الهروب من الاستثناء — الإصلاح دفعة واحدة بالاحتواء (run #39)

- **الفحص يكشف مسارًا واحدًا لكل دالة في كل تشغيل**: `bugprone-exception-escape`
  يبلّغ عن أول مسار هروب في الدالة فقط — ثبَت عمليًا في `fail_pending` نفسها:
  التشغيل #37 كشف `reserve`، والتشغيل #38 كشف نقل الـ `map`، والتشغيل #39
  كشف نسخ الـ `error`. **لا تصلّح مسارًا مسارًا أبدًا** — افحص الدالة كاملةً
  وكل دوال `noexcept` الشقيقة، وجرّد كل مسار ممكن يرمي، وصلّحها كلها في
  تعديل واحد.
- **نسخ `qcore::error` يرمي**: الـ `error` يملك سلسلتين نصيتين (`std::string`)،
  و`result<T>::err(error)` يأخذ الـ `error` بالقيمة فينسخه — النسخ قد يخصّص
  ذاكرة ويرمي (`bad_array_new_length`). داخل أي دالة `noexcept`، إما انقل
  الـ `error` (قيمة مؤقتة `rvalue` — النقل لا يخصّص)، أو احتوِ النسخ داخل
  `try/catch`.
- **نمط الاحتواء المعتمد** (كما في `fail_pending` بعد التشغيل #39): `try/catch`
  حول بناء الرد لكل عنصر على حدة؛ عند الإمساك باستثناء (فشل تخصيص فقط):
  سلّم خطأً يحمل الكود نفسه دون رسالة — `error` افتراضي + إسناد الكود
  (`int`) + نقل فقط، بلا أي تخصيص — حتى يُستدعى ردّ النداء (callback)
  مرة واحدة بالضبط لكل عنصر، وسجّل best-effort عبر
  `log_best_effort_noexcept`، وأكمل التفريغ لباقي العناصر. المسار الطبيعي
  يبقى مطابقًا تمامًا (الخطأ الكامل بالرسالة).
- **القرار المُسجَّل** (التشغيل #39): (أ) إزالة `noexcept` من `fail_pending`
  مرفوضة — مسار الإغلاق (`~channel` ← `close` ← `fail_pending`) يجب ألا
  يرمي، وإزالتها تنقل عبء الاحتواء لكل متصل مستقبلي؛ (ب) منع النسخ من
  أصله مرفوض كحل وحيد — خطأ بالكود فقط لكل ردّ يُفقد الرسالة في المسار
  الطبيعي، وتغيير عقدة ردّ النداء يمتد عبر `router`/`host`/الخطوة 2؛
  (ج) الاحتواء هو الحل — وهو بنيوي: أي استدعاء قابل للرمي يُضاف داخل
  الحلقة لاحقًا يبقى محتوًى تلقائيًا.
- **تدقيق `noexcept` في `qcore-ipc` كاملًا (2026-11-30)**: المسار غير
  المحتوى الوحيد كان نسخ الـ `error` في `fail_pending`. الباقي سليم
  ومُتحقَّق منه: `tick` و`close` و`on_transport_disconnected` و
  `on_reconnect_failed` — الجسم كله داخل `try/catch`؛ `enter_reconnecting`
  — استدعاءات `noexcept` فقط (`clock_->now()` افتراضية `noexcept`،
  `reconnect_delay_for_attempt`، `clear()`)؛ `invoke_response` — ردّ النداء
  داخل `try/catch`، والمعامل يُنقَل؛ `log_frame` — استدعاء واحد لـ
  `log_best_effort_noexcept`؛ `reconnect_delay_for_attempt` — حسابات
  صحيحة فقط؛ `has_handler` — بحث شفاف بلا تخصيص؛ `tokens_equal` —
  حلقة بايتات؛ `is_allowed` — مقارنة `std::find` فقط؛
  `system_clock_source::now` — `steady_clock::now()`؛ `reset()` /
  `buffered_bytes()` — `clear()` / `size()`؛
  `log_best_effort_noexcept` نفسه — `try/catch` داخلي.

## 6. قائمة التحقق الإلزامية قبل أي دفع يلمس كود ويندوز ‏(Windows Pre-Push Checklist)‏

أُضيفت بعد تشغيلَي CI رقم #42 ورقم #43 (2026-11-30): تشغيلان
متتاليان ضاعا على أخطاء تجميع بدائية داخل كود Win32 — ‏#42:
`include` ناقص (`protocol.hpp` في `process_win32.cpp`) وتمرير
`const` إلى `LPVOID` في `CreateProcessW`؛ ‏#43: استدعاء
`take_value()` على `result` معلن `const` في `main.cpp:106`
(C2662 — نفس فئة خطأ التشغيل #32 التي يمنعها §2 أصلًا؛ الدفعة
أعادت إدخالها والمراجعة لم تلتقطها). السبب الجذري واحد: البناء
يتم على لينكس، وملفات `*_win32.cpp` وبلوكات `#ifdef _WIN32` لا
تمرّ على المترجم المحلي إطلاقًا، فلا يكشفها `clang-tidy` المحلي
ولا اختبارات لينكس. لذلك: **ممنوع أي دفع يلمس كود ويندوز قبل
المرور على هذه القائمة سطرًا سطرًا** — على كل سطر جديد أو معدل،
وعلى إعادة تدقيق كامل لكود Win32 الذي غيّرته الدفعة الأخيرة.
دقيقتان من المراجعة اليدوية المركّزة على كل سطر داخل
`#ifdef _WIN32` قبل الدفع أوفر من تضييع 25 دقيقة في جولة CI
فاشلة. أي كود Win32 جديد يُدفع بأخطاء تجميع بدائية كهذه غير
مقبول.

1. **`const` وفئات القيم (value categories)**: راجع كل متغير `const`
   في أي سطر جديد أو معدل، وتأكد أنك لا تنادي عليه أي دالة غير
   `const` أو مؤهلة بـ `rvalue` — مثل `take_value()` على `const`
   أو بدون `std::move`. على وجه الخصوص: لا `const` أبدًا على أي
   `qcore::result<T>` سيُنقل منه لاحقًا (§2 يمنع هذا أصلًا — هذه
   القائمة تفرض التحقق منه، لا المنع وحده).
   (الدرس: التشغيل #43 — `const auto pipe_name` ثم
   `std::move(pipe_name).take_value()`؛ والتشغيل #32 — `const`
   على `created` قبل `take_value()`.)
2. **توقيعات Win32 APIs**: راجع كل استدعاء Win32 بحثًا عن معاملات
   تتطلب مؤشرًا **قابلًا للتعديل (mutable)** لا `const` — وعلى
   رأسها `lpEnvironment` و`lpCommandLine` في `CreateProcessW`،
   وأي معامل `LPVOID` أو `LPWSTR`. لا تستخدم أي cast
   (`const_cast` / `reinterpret_cast`) لإسكات خطأ نوع — أصلح
   `const` المتغير أو ملكيته بدلًا من ذلك.
   (الدرس: التشغيل #42 — `env.value().data()` من نوع
   `const wchar_t*` لا يتحول إلى `LPVOID`؛ الحل كان نسخة محلية
   mutable تعيش حتى رجوع الاستدعاء، لا cast.)
3. **`#include` الصريح والترتيب**: كل رمز أو كود خطأ أو نوع مستخدم
   داخل `*_win32.cpp` أو بلوك `#ifdef _WIN32` يجب أن يكون له
   `#include` صريح في **نفس الملف** — لا تعتمد على هيدرات غير
   مباشرة وصلت عرضًا (ولا على ما يصل على لينكس). و`windows.h`
   يأتي دائمًا أولًا، قبل `Aclapi.h` و`bcrypt.h` وأي هيدر يعتمد
   عليه.
   (الدرس: التشغيل #42 — `kIpcTransportError` و`kIpcTimeout`
   مستخدمان في `process_win32.cpp` دون تضمين `protocol.hpp`.)
4. **تحويلات الأنواع تحت `/W4`**: راجع كل تحويل بين `size_t`
   و`DWORD` / `int` (وأي تضييق آخر) لتجنب أخطاء أو تحذيرات
   التضييق على MSVC — استخدم `static_cast` بعد التحقق من الحدود،
   أو أثبت أن القيمة مقيدة بالبناء (مثلًا: العدد ≤ حدثين، أو حجم
   الإطار ≤ سقف البروتوكول).
5. **القاعدة العامة**: دقيقتان من المراجعة اليدوية المركّزة على كل
   سطر داخل `#ifdef _WIN32` قبل الدفع أوفر من تضييع 25 دقيقة في
   جولة CI فاشلة. ملخص المراجعة يجب أن يذكر صراحةً — لكل نقطة من
   النقاط 1–4 — ماذا فُحص وماذا وُجد؛ غياب هذا البيان يعني أن
   القائمة لم تُطبَّق.

## 7. وضع `clang-tidy` على الملفات المتغيرة فقط — سجل قفل (2026-12-01)

هذا القسم سجل قفل (lock record) للتصميم النهائي المُثبَت لوضع
الملفات المتغيرة في وظيفة `static-analysis (clang-tidy)`، كما
دُمج في PR #6. أي تغيير مستقبلي على هذا التصميم يجب أن يُناقش
ضد هذا السجل، لا أن يُشتق من الصفر.

### الأوضاع الثلاثة

الوظيفة تعمل عبر إجراء محلي مركّب
(`.github/actions/clang-tidy-changed`، PowerShell فقط، بلا Node).
أسماء الوظائف والفحوص لم تتغير، ولا وظيفة أخرى لُمست.

- **full** — سلوك ما قبل هذا التغيير حرفيًا: نفس الـ configure
  ونفس البناء بـ `CMAKE_CXX_CLANG_TIDY`. يعمل على كل push إلى
  `main`، وعلى أي حدث غير PR، وكلما وُجد محفّز احتياطي.
- **changed** — نفس الـ configure مضافًا إليه
  `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`، ثم `clang-tidy` مباشرة
  على كل ملف C++ متغير (`-p <buildDir>` و`--extra-arg=/EHsc`
  قبل اسم الملف)، بالتوازي، بكود خروج لكل ملف، والفشل في
  النهاية بعد إكمال الكل.
- **skip** — لا ملف C++ تغيّر ولا محفّز احتياطي: تنجح الوظيفة
  سريعًا مع `::notice::` (checkout + detect فقط). الوظيفة لا
  تُتخطى بالكامل أبدًا.

### محفّزات الرجوع الكامل (full fallback)

تغيير أو حذف أيٍّ مما يلي يفرض الوضع الكامل: الهيدرات
(`.h/.hpp/.hxx/.inl/.ipp/.hh/.inc`)، `.clang-tidy`، ملفات
CMake والبناء (`CMakeLists.txt`، `*.cmake`، `cmake/**`،
`CMakePresets.json`، `vcpkg.json` وملفات إعداد vcpkg)، مؤشر
الـ submodule الخاص بـ vcpkg، `.gitmodules`، أي شيء تحت
`.github/**`، تغييرات النوع (type changes)، المسارات ذات
أحرف التحكم، إضافة إلى شبكة أمان `engine`/`apps` (ملفات C++
المصدرية معفاة فقط ما دامت موجودة؛ حذف ملف مصدري C++ يفرض
الوضع الكامل). أي فشل في الكشف يرجع إلى الوضع الكامل مع
`::warning::` — لا تخطٍّ صامت أبدًا. صفر تطابقات في قاعدة
بيانات التجميع (compile DB) في وضع changed فشل صريح، لا نجاح
صامت.

### قرارات تصميم مقفولة

- الـ checkout الخاص بوظيفة tidy يستخدم `fetch-depth: 0` مع
  `submodules: false` (تاريخ كامل لحساب merge-base؛ وvcpkg
  يُهيَّأ سطحيًا بعمق 1 في خطوة مشروطة قبل استعادة كاش
  vcpkg). انحراف الجلب السطحي (shallow fetch + fetch base
  SHA) رُفض في المراجعة المستقلة ولا يُعاد فتحه دون مراجعة
  جديدة.
- `-DCMAKE_CXX_SCAN_FOR_MODULES=OFF` على خطوة الـ configure
  في وضع changed فقط: المشروع لا يستخدم وحدات C++20
  (modules)؛ وبدون هذا العلم تشير أوامر قاعدة البيانات إلى
  ملفات استجابة `.obj.modmap` لا ينتجها إلا بناء فعلي، فيفشل
  كل ملف بخطأ `clang-diagnostic-error` (تشغيل الإثبات #53).
  إذا اعتُمدت الوحدات يومًا، يجب إعادة النظر في وضع changed
  وإضافة `.ixx`/`.cppm` إلى محفّزات الرجوع الكامل.
- `--extra-arg=/EHsc` موجود عمدًا في مكانين: `run.ps1` و
  `cmake/QassimzCompiler.cmake`، مع إحالة متبادلة في التعليقات
  بينهما. لا تحذف أحدهما بحجة التكرار.
- تشخيصات `run.ps1` الدائمة: إصدارات الأدوات كاملة، رمز
  المترجم من أول إدخال في قاعدة البيانات (يجب أن يكون
  `cl.exe` لا `clang-cl`)، وجرد قاعدة البيانات مفلترًا
  بامتدادات C++ قبل المقارنة بالمصادر المتتبعة، مع طباعة
  الإدخالات المستبعدة وتحذير اتجاهي (زائد مقابل ناقص).
- كشف الملفات يستخدم `Test-FileExists`
  (`[System.IO.File]::Exists`) لا `Test-Path`: الأخير يفسّر
  `::` في أسماء الملفات كصيغة مزوّد (provider syntax) في
  PowerShell.

### Evidence — سجل الإثبات والدمج

| Run | Commit | الحدث | النتيجة |
|-----|--------|-------|---------|
| #52 | `5d41d89` | PR #6، تنفيذ حقيقي | full، الـ 7 وظائف خضراء، صفر تحذيرات |
| #53 | `fbde63d` | إثبات changed الأول | فشل متوقع: كشف عيب `.modmap` (أُصلح بعلم SCAN في `6ea9bc5`) |
| #55 | `5b3b689` | إثبات changed الثاني | فشل متوقع وكل المعايير محققة (انظر أدناه) |
| #56 | `810391f` | PR #6 بعد التراجع عن الإثبات | full، الـ 7 وظائف خضراء، صفر تحذيرات |
| #57 | `e5cc24a` | push إلى `main` (دمج PR #6) | full، الـ 7 وظائف خضراء، 18m 58s، 415/415 |

سطور الوضع (mode lines) بالنص كما ظهرت في السجلات:

- #55: الوضع الطبيعي full (محفّز `.github`) ثم تجاوز الإثبات
  إلى changed على ملفين؛ `version.cpp` خرج بـ 0 دون أي
  تشخيص، و`config.cpp` خرج بـ 1 على انتهاك الأقواس المتعمد
  فقط (`93:25`)؛ لا ذكر لـ `modmap` في السجل؛ الجرد
  45/45/44/1 مع استبعاد `qassimz-host.rc`؛
  `Matched 2 of 2`.
- #56: `mode=full`، السبب:
  `Full fallback triggered by: .github/actions/clang-tidy-changed/action.yml (+4 more)`؛
  صفر `::warning::`؛ الفرق عن `main` خمسة ملفات بالضبط
  (+885/−4) بلا أي بقايا إثبات.
- #57: `clang-tidy mode=full count=0 reason=Event 'push' always runs the full check.`؛
  صفر `::warning::` وصفر `::error::`؛ crash-test:
  `RESULT: PASS (all hard gates passed)`.

سجل الدمج: PR #6 (`phase04/tidy-changed-only` عند `810391f`)
دُمج إلى `main` في `e5cc24ad07686a9814a4c77bd36d358a04d69dba`
بتاريخ 2026-12-01، بعد مراجعة مستقلة لرن #56 وموافقة صريحة
من المالك؛ فحص ما قبل الدمج أكد أن `main` عند `1aa7051` وأن
حالة الدمج `clean` بلا تعارضات.

ملاحظة وضع skip: لم يُرصد حيًّا بعد حتى هذا السجل. طلبات
السحب التوثيقية البحتة لا تُطلق CI أصلًا بسبب `paths-ignore`
(`docs/**` و`**/*.md`)، فلا رن يظهر عليها. أول رصد حي لوضع
skip سيكون على أول PR يلمس ملفًا غير مُتجاهل وغير C++.

قاعدة الـ PRs التوثيقية البحتة: أي PR تطابق كل ملفاته
`paths-ignore` (`docs/**` و`**/*.md`) لا يُطلق أي رن CI، فلا
توجد checks عليه. يُسمح بدمج PR كهذا بدون checks فقط بعد
التحقق من أن الـ diff خالٍ تمامًا من أي تغيير في الكود أو
CMake أو `.github/` أو الاختبارات، وبموافقة صريحة من المالك
على الدمج. أي ملف واحد خارج النطاق التوثيقي يُخرج الـ PR من
هذه القاعدة ويعيده إلى بوابات CI العادية.

قرار D-31 (2026-12-06، Order 48): يُترك `paths-ignore` كما هو،
بلا أي job خفيف دائم. السبب: لا توجد حماية فروع (branch
protection) على main، فغياب الـ checks على الـ PRs التوثيقية
لا يحظر شيئًا، وقاعدة الـ PRs التوثيقية أعلاه (التحقق من خلو
الـ diff من أي تغيير كود أو CMake أو `.github/` أو اختبارات،
مع موافقة صريحة من المالك) تغطي الدمج بأمان. يُعاد النظر في
هذا القرار فورًا إذا فُعّلت حماية الفروع أو الـ required
checks، لأن PR توثيقيًا عندها سيعلق بلا نتائج فحص.

## 8. درس رن #111 — القيمة الفعلية وقت البناء، مش وجود السطر (2026-12-03)

رن #111 فشل في جوب `/analyze`: اكتشاف اختبارات `qcore-base-tests.exe`
ضرب timeout عند 5 ثوانٍ، رغم أن `CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT`
كان مضبوطًا على 30 في `CMakeLists.txt` الجذري قبل أي `add_subdirectory`.
وجود السطر في الملف لم يكن دليلًا على أن القيمة طُبّقت فعليًا.

القاعدة المستخلصة: **نتأكد من القيمة الفعلية وقت البناء، مش من وجود
السطر في الملف.** أي إعداد يعتمد على متغير عام يجب أن يُطبع بقيمته
الفعلية في سجل الـ configure (`message(STATUS ...)`)، وأن يُمرَّر صراحة
في موضع الاستخدام كلما أمكن — كما فُعل هنا: `DISCOVERY_TIMEOUT 30`
صريح في مواضع `gtest_discover_tests` التسعة كلها، مع إبقاء المتغير
العام وطباعة قيمته وطباعة `cmake --version` في خطوات الـ configure.

نقاط ملزمة مضافة (2026-12-03):

- قيمة مهلة اكتشاف الاختبارات تعيش في متغير واحد فقط:
  `QASSIMZ_GTEST_DISCOVERY_TIMEOUT` في `CMakeLists.txt` الجذري. أي رقم
  مكتوب بالحرف (30 أو 60 أو غيره) في أي موضع نداء `gtest_discover_tests`
  يُعتبر خطأ — المواضع التسعة كلها تمرّر المتغير نفسه.
- الـ configure يفشل (`FATAL_ERROR`) لو المتغير العام
  `CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT` اختلف عن متغير المشروع،
  فالتحقق شرط يُنفَّذ وقت البناء، مش قاعدة مكتوبة في وثيقة. وكلا
  المتغيرين يُطبع باسمه وقيمته في سجل الـ configure.
- أي push على PR يُشغّل الـ workflow كاملًا: `paths-ignore` في أحداث
  `pull_request` يُقيّم diff الـ PR كله مقابل القاعدة، مش الكوميت
  الواحد. الدفعة التوثيقية على PR فيه تغييرات كود ليست مجانية — رن
  #111 اشتغل على كوميت توثيقي وفشل.

## 9. بوابات defect-sweep — Commit 0 وCommit 1 (2026-12-03)

- **`/WX` (Commit 0، CI-05):** تحذيرات المترجم أخطاء في كل بناءات MSVC.
  الشجرة الأساسية كانت نظيفة عند `/W4` قبل التفعيل (رن #119: صفر سطور
  `warning C` في جوب `/analyze` الذي يترجم الشجرة كلها بـ `/W4` +
  `/analyze`)، فالـ `/WX` يثبّت الحالة ولا يخفي دينًا قائمًا.
- **CFG/CET (Commit 1، CI-05):** `/guard:cf` (ترجمة وربط) و`/CETCOMPAT`
  على كل الأهداف، مع خطوة تحقق `dumpbin /headers` في جوب release تؤكد
  وجود علامات CFG وCETCOMPAT في `qassimz-host.exe` و
  `qassimz-ipc-worker.exe` وتُفشل الـ CI عند غيابها.
- **استثناء ASan (CI-04):** إعداد ASan مستثنى من `/DEPENDENTLOADFLAG`
  ومن CFG/CET معًا، لسبب واحد موثّق: مكتبات ASan الديناميكية
  (`clang_rt.asan_dynamic-x86_64.dll`) ليست في System32 ولا مجلد
  التطبيق وليست مُجهزة بـ CFG، فتقييد محمّل DLL أو فحوصات CFG على
  نداءات غير مباشرة داخلها قد يُفشل بدء العملية. فحوصات
  `/DEPENDENTLOADFLAG` (probe الـ DLL) تعمل في إعدادات Debug وRelease
  و`/analyze`، وهي الإعدادات التي تُشحن فعليًا؛ ASan إعداد تشخيصي.
- **بوابة `GTEST_SKIP` (CI-03):** كل خطوة اختبار تُصدر تقرير JUnit XML
  (`--output-junit`)، وخطوة بوابة تشغّل
- MSVC /analyze runs as a single job (`static-analysis (MSVC /analyze)`): it configures `windows-msvc-analyze`, builds it once so every TU is /analyze-compiled, runs the full ctest for that preset with `--output-junit junit-windows-msvc-analyze.xml`, and applies the count gate above. There is no shard object handoff and no second build.
  `.github/scripts/check_gtest_skips.py` ضده. قائمة السماح
  `ALLOWED_GTEST_SKIPS` في `ci.yml` **فارغة افتراضيًا — صفر تخطيات
  مسموحة**. أي استثناء مستقبلي يُسجَّل بالاسم الكامل (`Suite.Test`)
  مع السبب وشرط/تاريخ الإزالة هنا وفي `ci.yml` معًا. اختبار إطلاق
  الـ worker ممنوع من القائمة نهائيًا: فشل الإطلاق `FAIL` لا `SKIP`.
  البوابة fail-closed: تقرير JUnit مفقود أو غير قابل للقراءة يُفشل
- **بوابة المستخدم القياسي (Phase 06 Step 4.1/4.2):** خطوة في جوب
  release تشغّل `qcore-security-standard-user-tests` تحت حساب محلي
  قياسي مؤقت بملف محمّل (`.github/scripts/run_as_standard_user.ps1`)
  لأن الـ runners المستضافة مسؤولون مع تعطيل UAC. التشغيل خارج
  ctest (لا JUnit)، فالسكربت يثبّت عدد النجاح بالضبط ويُفشل عند أي
  FAILED أو SKIPPED. لا تُفعَّل `QASSIMZ_STANDARD_USER_TESTS` في CI:
  التسجيل في ctest يشغّل الـ exe بتوكن المسؤول فيفشل حارس عدم
  الارتقاء داخل الـ suites نفسها.
  البوابة، لا يمرّرها.
- **بوابة الـ worker المشحون (D-04/I-02):** جوب `prod-worker` يبني
  الـ worker الإنتاجي ويفحص بايتاته بـ
  `.github/scripts/check_prod_worker.py`. ما تثبته البوابة بالضبط:
  **no known demo strings in ASCII or UTF-16LE** — الأنماط الثمانية
  المعروفة (`demo.*` ومتغيرا fault-mode) بصيغتيها. سلسلة مُعاد
  تسميتها أو مقسومة لن تُكتشف؛ الضمان البنيوي هو فصل D-04 نفسه
  (مكتبة object إنتاجية منفصلة، بلا `QASSIMZ_TESTING` في البناء
  المشحون)، والمسح سلك إنذار فوقه لا بديل عنه.
- **اختبارات `release-cxx23` (CI-01):** تعمل فعليًا من Commit 1
  (`run-tests: true`) وتخضع لبوابة التخطيات نفسها.
- **تغطية clang-tidy للهيدرز (CI-06):** أي تعديل هيدر (بما فيه
  `.tpp`) يفرض وضع tidy الكامل عبر `detect.ps1`، و`HeaderFilterRegex`
  يشمل هيدرز `engine/` و`apps/` معًا.

## 10. NOLINT inventory (DOC-01)

`grep -rn NOLINT engine/ apps/` returns exactly these lines —
any new `NOLINT` must update this list in the same change:

Production (10, each line-scoped and justified in
`docs/BASE_AUDIT.md`):

- `engine/qcore-base/include/qcore/config.hpp:31` —
  `NOLINTNEXTLINE(bugprone-exception-escape)`
- `engine/qcore-base/include/qcore/result.hpp:48` —
  `NOLINT(bugprone-exception-escape)`
- `engine/qcore-storage/src/rollback_store.cpp:295` —
  `NOLINT(bugprone-exception-escape)`
- `engine/qcore-storage/src/rollback_store.cpp:270` —
  `NOLINT(clang-analyzer-unix.BlockInCriticalSection)` (F-09:
  verified-regular-file read under `mutex_`; see BASE_AUDIT #7)
- `engine/qcore-diagnostics/src/diagnostics.cpp:876` —
  `NOLINTNEXTLINE(clang-analyzer-core.NullDereference)`
- `engine/qcore-host/src/window.cpp:315` —
  `NOLINTNEXTLINE(performance-no-int-to-ptr,bugprone-int-to-pointer-cast)`
  (line 310 is a comment mentioning the suppression, not a
  suppression itself)
- `engine/qcore-host/include/qcore/host/bridge.hpp:146` —
  `NOLINTNEXTLINE(bugprone-exception-escape)`
- `apps/qassimz-host/src/crash_notice.cpp:34` —
  `NOLINT(bugprone-easily-swappable-parameters)` (ORDER 54 crash
  dialog; two adjacent path roots fixed by the order's signature;
  see BASE_AUDIT #8)
- `engine/qcore-project/include/qcore/project/object.hpp:42` —
  `NOLINT(bugprone-exception-escape)` (BASE_AUDIT #9; REG-165)
- `engine/qcore-project/include/qcore/project/property.hpp:142` —
  `NOLINT(bugprone-exception-escape)` (BASE_AUDIT #10; REG-165)

Tests (4, three intentional moved-from-state probes and one
allocator-ABI parameter order):

- `engine/qcore-base/tests/test_qcore_foundation.cpp:729` —
  `NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)`
- `engine/qcore-base/tests/test_qcore_foundation.cpp:749` —
  `NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)`
- `engine/qcore-base/tests/test_qcore_foundation.cpp:870` —
  `NOLINTNEXTLINE(bugprone-use-after-move)`
- `engine/qcore-plugin/tests/test_plugin_builtins.cpp:25` —
  `NOLINT(bugprone-easily-swappable-parameters)` (the
  allocator free's `(void* user, void* block)` order is fixed by
  the C ABI in ORDER 65 section 3.4; REG-166)

There is no "zero NOLINT" claim anywhere in the docs: the
policy is zero *unjustified* suppressions, with the inventory
above as the complete list.

The suppression baseline (`.github/scripts/suppressions_baseline.json`)
is **shrink-only**: `check_suppressions.py` refuses both a stale
baseline above the measured count and any `--update-baseline` run
that would raise a per-pattern count or the total. On a personal
repository, GitHub only enforces `CODEOWNERS` when an approving
review is required and a solo owner cannot approve his own PR, so
the script enforces monotonicity directly. By contrast,
`.github/scripts/expected_counts.json` tracks real tests and may
rise whenever a PR adds tests.

## 11. Linux job (CI-02)

`build-test-linux` on `ubuntu-latest` builds and tests the
portable units with GCC (`linux-gcc-debug`, `linux-gcc-asan`
with ASan+UBSan): qcore-base/logging/diagnostics/json,
qcore-ipc pure parts, qcore-security portable tests,
qcore-storage POSIX backend, and the apps' portable test
suites. Win32-only code is not compiled there and remains
Windows-CI territory (Win32 coverage rule). The same
GTEST_SKIP gate applies. `vcpkg.json` gates `webview2` to the
windows platform so the manifest installs on Linux.

## 12. إصدار `clang-tidy` المثبّت وانجراف الإصدار التالي (F-08)

وظائف `clang-tidy` الحاكمة في `ci.yml` تستخدم LLVM **22.1.8**
مثبّتًا بالـ SHA-256 (`df0e1ecf...6384`، خطوة
`Download LLVM 22.1.8 (pinned, Linux)` ونظيرتها على Windows).
هذا التثبيت **تبعية بوابة (gate dependency)**: تغييره تغييرٌ
في البوابة نفسها، لا ترقية أداة عابرة — يُراجَع كتغيير مقصود
بأرقام انجراف معروفة قبل أن يتحرك.

الانجراف المقاس عند LLVM **23.1.6** (الإصدار الرئيسي التالي،
قيس محليًا 2026-12-06 بنفس `.clang-tidy` وقاعدة
`linux-gcc-debug`):

- `bugprone-signed-bitwise`: ‏16 تشخيصًا في
  `engine/qcore-ipc/src/framing.cpp` و7 في
  `crash_format.hpp` (عبر TU الـ diagnostics).
- `performance-prefer-single-char-overloads`: ‏9 تشخيصات في
  `engine/qcore-diagnostics/src/diagnostics.cpp`.
- `clang-analyzer-unix.BlockInCriticalSection`: تشخيص واحد في
  `rollback_store.cpp:270` — عولج في F-09 (انظر §10 و
  BASE_AUDIT #7).

المراقبة المستمرة: `.github/workflows/tidy-next.yml` يشغّل
23.1.6 على قاعدة Linux ويطبع عدد التشخيصات — **warn-only**
بالكامل (جدولة أسبوعية + `workflow_dispatch` فقط، لا
`pull_request` أبدًا لأن المستودع عام؛ كل خطوة
`continue-on-error`؛ و`WarningsAsErrors` يُلغى من سطر الأوامر).
الوظائف المثبّتة في `ci.yml` و`.clang-tidy` لا تُلمس. عند
الانتقال إلى إصدار رئيسي أحدث: حدّث رقم الإصدار في
`tidy-next.yml` ليبقى دائمًا على «التالي»، وراجع أرقام
الانجراف قبل تحريك التثبيت.

تثبيت الـ wheel في `tidy-next.yml` مثبّت بالـ hash
(`--require-hashes`): ‏`clang-tidy==23.1.6` بعجلة manylinux
x86_64 وSHA-256
`d1e5374190dec5976901dde4881eba7a11ce38f3c65b84c5364ac59f26ff042d`
(تحقّق منه مقابل أرتيفاكت PyPI عند التثبيت، 2026-12-06).
أرقام الانجراف أعلاه قِيست بهذا البناء بالضبط. أي تحديث
للإصدار يحدّث الـ hash معه في نفس التغيير.

## 13. قيد بارسر الـ bridge: لا arrays في أي payload

قيد محرك موثّق (لا كود في هذا القيد): بارسر JSON عندنا يرفض
الـ arrays رفضًا قاطعًا — `bad_json("arrays are not
supported")` عند `engine/qcore-json/src/json.cpp:214`،
والـ bridge يشترط أن يكون `payload` كائنًا
(`engine/qcore-host/include/qcore/host/bridge.hpp:15`).
الأنواع المدعومة: objects/strings/numbers/booleans/null
فقط.

النتيجة العملية: أي قائمة (ملفات، نتائج فحص، عناصر) تُرسل
كـ **objects** لا arrays — مثلًا كائن بمفاتيح مرقّمة أو
كائنات متداخلة بمعرّفات — في كل payload يمر بالـ bridge أو
بأي مستهلك لـ qcore-json. من يحتاج قائمة حقيقية يحتاج تغيير
بارسر مقصودًا بأمر مستقل، لا التفافًا صامتًا.

## 14. سجل تغييرات المحرك (ENGINE_CHANGE_REGISTER)

- **القاعدة:** أي PR يلمس مسارًا تحت `engine/` لازم يضيف قيد `REG-xxx` جديدًا في `docs/ENGINE_CHANGE_REGISTER.md` في نفس الـ PR.
- **محتوى القيد:** الحقول الثمانية اللي السجل بيعرّفها في قسمه §0: التاريخ، الـ PR وكوميت الدمج، ما تغيّر، لماذا، الملفات، الثوابت والقيم، كيف تراجع، وكيف تضبط.
- **تخصيص المعرّف:** خد الرقم الحر التالي بعد أعلى `REG-xxx` موجود، ممنوع إعادة استخدام معرّف أو إعادة ترقيمه أبدًا، وضيف القيد في فهرس §1 من السجل وفي §2.
- **القيم الحيّة:** لو التغيير بيحط أو بيعدّل قيمة مدرجة في §3 من السجل، حدّث الصف ده في نفس الـ PR.
- **الإعفاء الوحيد:** PR كل مساراته تحت `engine/` واقعة تحت `engine/<module>/tests/` أو هي `engine/<module>/tests/CMakeLists.txt`. مفيش إعفاء تاني.
- **مكان الإنفاذ:** الـ workflow `.github/workflows/engine-register.yml`، الجوب `engine-register`، السكربت `.github/scripts/check_engine_register.py`. البوابة الحمرا بتمنع الدمج، والبوابة ميكانيكية مش عادة مراجعة.
- **ليه workflow مستقل مش جوب جوّه ci.yml:** (محدَّث 2026-12-07، PR #75) قبل #75 كان `pull_request.paths-ignore` في ci.yml بيغطي `docs/**` و`**/*.md`، فـ PR توثيقي كان ممكن يعدّي من غير أي رن، وبوابة جوّه ci.yml كانت تغيب بالظبط لما PR توثيقي يلمس السجل. من #75 بقى `pull_request` مش بيتجاهل الوثائق، فـ PR توثيقي بيشغّل المصفوفة كاملة — لكن `push` لسه بيتجاهل `docs/**` و`**/*.md` (وده مقصود: دمج توثيقي على main مش بيشغّل مصفوفة كاملة). الـ workflow المستقل فضل مستقل لأنه مش مربوط بالمصفوفة، بيخلص في ثواني، وبيغطي الحالة اللي ci.yml لسه بيتخطاها على `pull_request` وهي PR بيلمس `LICENSE` بس.

## 15. Known third-party false positive: MSVC C6326 from GoogleTest (2026-12-07)

- **What fires:** MSVC `/analyze` warning C6326 on `EXPECT_*`/`ASSERT_*` in test code.
- **Where it comes from:** GoogleTest's `GTEST_AMBIGUOUS_ELSE_BLOCKER_`, which expands to `switch (0) case 0: default:` in every `EXPECT_*`/`ASSERT_*` (`gtest/internal/gtest-port.h:711`).
- **Why it cannot be suppressed at the source:** `/analyze:external-` cannot suppress it because the expansion happens inside the test `.cpp`, not in an external header.
- **Suppression scope:** the C6326 suppression is limited to test targets only, applied through the helper `qassimz_suppress_gtest_c6326` in `cmake/QassimzCompiler.cmake`: by `qassimz_configure_test_target` for every test target, and directly to `qassimz-ipc-worker-prod-tests` in `apps/qassimz-ipc-worker/tests/CMakeLists.txt` because that target must not receive `QASSIMZ_TESTING`. Two test-fixture DLLs, `qcore-probe-dll` and `qcore-probe-dll-delayload`, are configured through `qassimz_configure_test_target` and therefore carry it too; they exist only for the security tests. No engine library and no product target carries it: it is not set globally, not in `CMakePresets.json`, and not per-file; no per-file pragma suppression is used.


## 16. أمر ثابت: أخطاء متكررة لازم تتجنبها (MUSE_STANDING_RULES)

- **الملف:** `docs/MUSE_STANDING_RULES.md` — تسعة بنود، كل بند فيه الغلطة اللي اتكررت، ودليلها برقم الرن والجوب والكوميت والملف والسطر، والسلوك الصح اللي بيحل مكانها. البندان 8 و9 اتضافوا بعد السبعة الأولى: البند 8 هو تشغيل البوابة المحلية قبل كل دفع، والبند 9 هو قاعدة إن الاختبارات تطلع مع التغيير والشغل الاستكشافي يبقى في `experiments/`.
- **الالتزام:** أي شغل على الريبو ده يقرأ الملف ده قبل ما يلمس فرع، والبند المنطبق لازم يبان إثباته في جسم الـ PR نفسه.
- **العلاقة بالقواعد اللي فوق:** الملف مش بديل عن أي قسم هنا؛ القسم 1 (tidy محلي)، والقسم 3 (مراجعة Win32 قبل الدفع)، والقسم 6 (قائمة ما قبل الدفع) هي البوابات، والملف بيسمّي الأخطاء اللي البوابات دي كانت هتمسكها لو اتشغلت.
- **بند 2 وحدوده:** منع الكتم مطلق في كودنا. الاستثناء الوحيد المسموح هو كتم C6326 الكاذب من GoogleTest بالشكل الموثّق في القسم 15 (helper واحد `qassimz_suppress_gtest_c6326`)، وأي كتم تاني — pragma في ملف أو `/wd` على هدف — مرفوض.

## 17. بوابة رخصة FFmpeg: لا GPL ولا nonfree في ربط المحرك (2026-12-12)

`engine/qcore-codec` يربط FFmpeg تحت LGPL، وهذا ما يُبقي المحرك مغلق المصدر
(`docs/adr/ADR-001-codec-boundary.md`, قرار 2026-12-12). القرار كلمة واحدة بعيدة
عن الانزلاق: port الـ`ffmpeg` فيه feature اسمه `gpl`، و`all-gpl` و`all-nonfree`
أسوأ منه.

`python3 .github/scripts/check_ffmpeg_licence.py` يفحص ثلاثة أشياء:

1. `vcpkg.json`: ميزات `ffmpeg` يجب أن تكون داخل قائمة مسموحة صريحة. `gpl`,
   `all-gpl`, `nonfree`, `all-nonfree` و`all` مرفوضة بالاسم، وأي ميزة غير
   معروفة مرفوضة أيضاً، لأن القائمة نفسها هي مراجعة الرخصة: إضافة ميزة تعني
   تعديل الملف بقرار، لا انزلاقاً. و`default-features` يجب أن تكون `false`،
   وإلا أضاف الـport مجموعته الافتراضية فوق القائمة.
2. الخطة المحلولة: مع وجود شجرة الـports، كل ميزة مطلوبة يجب أن تكون موجودة في
   الـport عند الـbaseline، ولا port في إغلاق الاعتماديات يجوز أن يعلن رخصة من
   عائلة GPL. `LGPL` ليست `GPL`: `mp3lame` هي `LGPL-2.0-only` ومسموحة، ولهذا
   المطابقة هي "GPL غير مسبوقة بحرف L" وليست بحثاً عن نص جزئي.
3. سطر configure: `--enable-gpl` و`--enable-nonfree` يفشّلان البوابة أينما ظهرا،
   في سجل بناء vcpkg (`--buildtrees`) أو في أي مُدخل بناء داخل الشجرة (CMake،
   scripts، workflows، triplets). الـport يضيف `--enable-gpl` فقط لميزة `gpl`
   (`ports/ffmpeg/portfile.cmake`)، فالفحص الأول يغطي نفس الأرض من الطرف الآخر؛
   هذا يمسك سطر configure مكتوباً باليد يتجاوز الـport.

`--self-test` يزرع مخالفة واحدة لكل قاعدة ويثبت أن كل واحدة تفشل. البوابة تُشغَّل
في `platform-gates` بخطوة واحدة، ورسالة الفشل تقول ما الذي تحميه لا مجرد أنها
فشلت.
