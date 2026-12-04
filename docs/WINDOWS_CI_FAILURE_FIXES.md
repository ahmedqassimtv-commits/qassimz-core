# ملخص إصلاحات إخفاقات Windows CI

## النطاق والنتيجة

عالجت تغييرات هذا الفرع إخفاقات Windows ASan، ثم راجعت الإخفاقات المتبقية في
تشغيل CI رقم **127** على الفرع `fix/defect-sweep-65`، والذي كان مبنيًا على
الالتزام `92b362ecc2fa8688da724fe47b0f99f6dd93e7b8`. شملت المراجعة:

- `build+test (windows-msvc-debug)` — job `144719496449`
- `build+test (windows-msvc-release)` — job `144719496882`
- `build+test (windows-msvc-release-cxx23)` — job `144719496492`
- `static-analysis (clang-tidy)` — job `144719496599`
- `static-analysis (MSVC /analyze)` — job `144719496562`

لم تكن تغييرات الإصلاح موجودة في تشغيل #127، لذا سجلاته توثق سبب المشكلة قبل
الإصلاح ولا تثبت نجاح النسخ المعدلة.

## إخفاقات اختبارات Windows

ظهرت الاختبارات الثلاثة الأولى نفسها في وظائف Debug وRelease وRelease C++23:

1. `80 - Logging.LogInjectionNewlineEscaped (Failed)`
2. `120 - SecurityDpapiTest.RoundTripAndCorruptionDetection (Failed)`
3. `133 - SecurityHardeningTest.OpenFileNoReparseRejectsJunctionAndDetectsParentJunctionEscape (Failed)`

أظهرت السجلات أيضًا:

- `test_qcore_logging.cpp(183)`: وجود `CR` في نهاية سجل Windows ذي نهاية CRLF؛ عُدّل الاختبار للسماح بنهاية السطر الخاصة بالمنصة مع استمرار رفض محارف الأسطر داخل المحتوى.
- `test_security_dpapi_cred.cpp(207)`: رسالة خطأ العبث بالبيانات لم تتضمن `"corrupt or tampered"`؛ عولج تصنيف خطأ DPAPI الذي يعيده Windows (`ERROR_INVALID_DATA`).
- `test_security_hardening.cpp(457)`: `leaf_open.has_value()` كان `false` مع الرسالة `ancestor directory must not be a reparse point`؛ عُدّل التوقع ليتفق مع رفض المسار ذي الدليل الأب reparse point.
- `test_security_ipc_identity.cpp(217–220)`: فشل قراءة هوية عميل الـ named pipe؛ عولجت إعدادات QOS ومزامنة الاختبار.
- `test_ipc_transport_win32.cpp`: فشلا `MalformedMessageClosesChannel` و`OversizedMessageRejected`؛ عولج ترتيب الاتصال والإغلاق في الاختبار وإعداد QOS.
- `test_storage_atomic_file.cpp(271)`: `under_file.has_value()` كان `true` والمتوقع `false`؛ عولج سلوك مسار Windows عندما يكون أحد مكوناته ملفًا لا دليلًا.
- `test_host_identity.cpp(141)`: ملف `ui/index.html` غير موجود بجوار اختبار المضيف؛ أضيف تجهيز ملفات واجهة الاختبار.
- `test_worker_process_win32.cpp(173, 201)`: لم يُعثر على worker executable؛ أضيف تجهيز executable الاختبار في مجلد `bin` المتوقع.

تتقاطع هذه الإخفاقات مع أسباب ASan الخاصة باختبارات Windows، وليست إخفاقات
جديدة مستقلة في Debug أو Release أو C++23.

## static-analysis (clang-tidy)

عالجت التحذيرات التي أوقفَت البناء:

- `performance-no-automatic-move` بسبب متغيرات `const` قبل الإرجاع.
- `cppcoreguidelines-special-member-functions` في حارسي RAII.
- استخدام `optional::value()` داخل دالة `noexcept`.
- catch فارغ، وتحذيرات احتمال خروج استثناء من destructor أو callback معلن `noexcept`.
- تمرير `string_view::data()` إلى SQLite دون ضمان إنهاء النص بـ NUL.
- تحذير `parsed_store_state` حول نقل `std::map` في MSVC STL؛ أضيف suppression
  موضعي مع توثيقه في جردي NOLINT، باعتباره إيجابيًا كاذبًا لمسار
  `std::map` مع `std::allocator`.

## static-analysis (MSVC /analyze)

أظهر السجل `C6387` عند تمرير `raw_cred` إلى `CredFree`، مع `C2220` نتيجة
معاملة التحذير كخطأ. أصبح الاختبار يتحقق من المؤشر قبل استخدامه أو تحريره،
ويظل يسجل إخفاقًا إذا نجح `CredReadW` دون إرجاع credential.

## الملفات التي تغيرت

**كود الإنتاج:**

- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/include/qcore/security/dpapi.hpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/src/dpapi_envelope.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-storage/src/io_backend_win32.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/src/authenticode_win32.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/src/process_hardening_win32.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/src/crypto_win32.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/src/ipc_identity_win32.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-ipc/src/channel.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-storage/src/rollback_store.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-storage/src/database.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-host/src/webview.cpp`

**الاختبارات وتجهيزها والتوثيق المرتبط:**

- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-logging/tests/test_qcore_logging.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/tests/test_security_dpapi_cred.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/tests/test_security_hardening.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-security/tests/test_security_ipc_identity.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-ipc/tests/test_ipc_transport_win32.cpp`
- `/home/runner/work/qassimz-core/qassimz-core/engine/qcore-host/CMakeLists.txt`
- `/home/runner/work/qassimz-core/qassimz-core/apps/qassimz-ipc-worker/tests/CMakeLists.txt`
- `/home/runner/work/qassimz-core/qassimz-core/docs/BASE_AUDIT.md`
- `/home/runner/work/qassimz-core/qassimz-core/docs/CI_GUARDRAILS.md`
- `/home/runner/work/qassimz-core/qassimz-core/docs/WINDOWS_CI_FAILURE_FIXES.md`

لم تتغير واجهة المستخدم المعتمدة، إعدادات CI، أو خيارات التحذيرات `/W4` و`/WX`
و`UNICODE`.

## الالتزامات

كل إصلاح أدناه دُفع إلى `fix/defect-sweep-65`:

| SHA | الملخص |
|---|---|
| `86b19efe91084e2ed06b72ca2c6f43e7f5beb573` | إصلاح إخفاقات اختبارات Windows ASan |
| `61c5bdd8b94436844a31d85a49b686be6d8da526` | معالجة مسارات التخزين التي تحتوي مكونًا ليس دليلًا |
| `2a83100f4e1a93e8b70912f2ec5274c40013a0cb` | إصلاح تحذيرات النقل التلقائي في clang-tidy |
| `f59cb1dab6ba96053649539a583fb2976211626e` | جعل حارسي Windows RAII غير قابلين للنسخ |
| `bb7392972ba1ebf7a2d37d092146d53b9d09666b` | تجنب الوصول إلى optional بطريقة قد ترمي |
| `9f48706b33b61d904ecb6f33aac746a44083a033` | توضيح معالجة catch الخاصة بالتراجع |
| `5333ff9396c1abbf9283e0ec5495d37fd273a9da` | تمرير نصوص منتهية بشكل صحيح إلى SQLite |
| `cc5953e3531c435e99d186b2b527ff676c797c4f` | منع استثناءات destructor قاعدة البيانات من الخروج |
| `d819b95ecd1fdd849de9862482f01435145dd0f0` | منع استثناءات تسجيل رفض التنقل من الخروج |
| `091bb054555a1a15cb8079923517da68eb9789c4` | توثيق إيجابي MSVC الكاذب في نقل map |
| `2b82951caafae513539fc6b53bb81ff5c2532ea3` | حماية اختبار credential قبل استخدام المؤشر وتحريره |

## التحقق

- `git diff --check` نجح في تغييرات الإصلاح السابقة.
- فحص الأسرار لم يجد أسرارًا في الملفات التي تغيرت.
- CodeQL لم يجد تنبيهات في اللغات التي اكتمل فحصها، لكنه انتهى بمهلة قبل
  إكمال جميع اللغات.
- حاولت تشغيل إعداد المشروع المحلي:
  `cmake --preset linux-gcc-debug`
  لكنه توقف قبل البناء لغياب
  `/home/runner/work/qassimz-core/qassimz-core/third_party/vcpkg/scripts/buildsystems/vcpkg.cmake`
  وNinja في البيئة. لذلك لم تُشغّل اختبارات محلية.
- أحدث تشغيل CI مرصود هو **#128** على SHA `2b82951caafae513539fc6b53bb81ff5c2532ea3`؛
  حالته `action_required` ولم تُنشأ له وظائف (jobs). تشغيل **#127** فشل على
  SHA أقدم `92b362e` قبل احتواء الفرع على إصلاحات هذه المهمة. بناءً عليه لا
  يوجد حتى الآن تشغيل CI مكتمل يثبت نجاح التغييرات.

**الخلاصة:** تمت مراجعة سجلات الإخفاقات وإيداع الإصلاحات، لكن نجاحها النهائي
يحتاج تشغيل CI بعد السماح بالتشغيل، أو بيئة Windows/MSVC مناسبة.
