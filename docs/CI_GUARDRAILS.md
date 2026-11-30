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

## 2. قائمة المنع الثابتة (Zero-Surprise Rules)

هذه أخطاء تكرر ظهورها في تشغيلات CI سابقة. ممنوعة منعًا باتًا في أي كود
جديد أو معدل:

- **منع المعاملات المتجاورة القابلة للتبديل**
  (`bugprone-easily-swappable-parameters`): استخدم `struct` مسمّى،
  أو أرجع `std::optional<T>`.
- **منع `opt->` في الاختبارات**
  (`bugprone-unchecked-optional-access`): استخدم
  `const auto& v = opt.value();` بعد `ASSERT_TRUE(opt.has_value())`.
- **منع هروب الاستثناءات و`catch` الفارغة**: أي تسجيل داخل `noexcept`
  أو destructor أو COM/Win32 callback يمر عبر `log_best_effort_noexcept`.
- **منع النسخ غير الضروري و`const` الخاطئ**: مرّر `const T&` للمعاملات
  غير المنقولة، واستخدم `constexpr std::string_view` للثوابت الساكنة،
  ولا تضع `const` على `qcore::result<T>` قبل
  `std::move(...).take_value()`.
  (الدرس: تشغيل #32 فشل بالخطأ C2662 لأن `created` أُعلن `const` ثم
  نُقل منه عبر `take_value()` ذي المؤهل `&&`.)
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
  انقل الحاوية بـ `std::exchange` / `std::move` وتكرّر على النسخة
  المحلية مباشرة، أو أزل `noexcept`.
  (الدرس: `router::has_handler` كانت تبني `std::string(type)` داخل
  `find`، و`channel::fail_pending` كانت تستدعي
  `ids.reserve(pending_.size())` — كلاهما `noexcept`.)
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
