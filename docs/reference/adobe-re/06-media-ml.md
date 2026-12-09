# 06 — خط الوسائط، GPU، والتعلّم الآلي

## 1. طبقة الترميز

Premiere لا يعتمد مُرمِّزاً واحداً، بل **مكدّس متعدد البائعين** يُختار حسب الصيغة:

| المكوّن | الملفات | التغطية |
|---|---|---|
| MainConcept | `mc_dec_*` / `mc_enc_*` / `mc_mux_*` / `mc_demux_*` (20) | AVC/H.264، HEVC (عبر `mc_enc_avcsr`)، MPEG-2، MPEG-4 Part 2، DV، AAC، MP3، تغليف MP4/MP2 |
| FFmpeg | `avcodec-59`, `avformat-59`, `avutil-57` | فك/تغليف واسع (يُستخدم في `ImporterFFMPEG`) |
| RED | `REDR3D-x64`, `REDDecoder-x64`, `REDCuda-x64`, `REDOpenCL-x64`, `ImporterREDServer.exe` | R3D مع تسريع GPU |
| ARRI | `ArriImageSdk.7.dll` + `arriimagesdk_plugins/*` (CPU/CUDA/OpenCL) | ARRIRAW |
| Sony | `SonyRawDev.dll` | Sony RAW |
| ProRes | `ProResOpt.dll`, `ExporterQuickTimeHost.prm` | ProRes encode/decode |
| DNxHR | `DNxHR.dll` | Avid DNxHR/HD |
| CineForm | `CFHDDecoder64`, `CFHDEncoder64` | CineForm |
| JPEG2000 | `kdu_as81R`, `kdu_vs81R`, `JP2KLib` (Kakadu) | DCP/JP2K |
| OpenEXR | `OpenEXR.prm` + `PlugIns/(AfterEffectsLib)/Format/OpenEXR.aex` | تسلسلات EXR |
| AVC-Intra | `AVCIntraEncoder.dll` | AVC-Intra |
| إطارات | `VfWFileWriter`, `AVIWriter`, `QTWriter`, `QTParser` | AVI/MOV قديم |
| صوت | `atl_audio`, `libmp3lame`, `libmpg123`, `PlatformAudioCodecs`, `AudioRenderer` | MP3/AAC/منصّة Windows |

**ملاحظة معمارية:** MainConcept يعمل كـ«مكتبة مغلقة» تتعامل معها الطبقات عبر
`CodecSupport.dll` و`MCSupport.dll`، بينما FFmpeg مضمَّن كـDLLs عادية. أي أن
إضافة صيغة جديدة عملياً = إضافة `.prm` مستورد/مصدّر + مكتبة فك الترميز.

## 2. مسار GPU (Mercury)

```
GPUSniffer.exe  →  GPUFoundation  →  RendererGPU / RendererCPU
                         │
                         ├─ CUDA   : cudart64_101 + cudart64_110 + PTX/CUDA
                         ├─ D3D11  : D3DCompiler_47 + HLSL/*.csod
                         ├─ OpenCL : OpenCL + PTX/CL/*.clz
                         ├─ Vulkan : VulcanControl / VulcanMessage5 / dvavulcansupport
                         └─ DirectML: DirectML.dll (لنماذج ML على GPU)
```

- **CUDA runtime مزدوج** (10.1 و11.0) = دعم بطاقات قديمة وحديثة في الوقت نفسه.
- **Vulcan** في Adobe ليس Vulkan بالضرورة: `SOFTWARE\Adobe\Vulcan\5.0` يشير إلى
  طبقة تجريد GPU قديمة (`dvavulcansupport`)، مع `VulcanControl`/`VulcanMessage5`.
- كل فلتر AE تقريباً له تنفيذ GPU اختياري عبر `xGPUFilterEntry` (52 إضافة).
- مخازن التظليل المُجمَّعة مسبقاً تُقلّل زمن الإقلاع على حساب الحجم (113 MB).

## 3. التعلّم الآلي

**المحرّك:** `onnxruntime.dll` (13.4 MB) + `DirectML.dll` (18.5 MB) +
`MLFoundation` + `MLAnalyzerHost` + `MLFeatureWrappers` +
`dvamachinelearning` + `dvamlprocessing` + `opencv_world452` (41.6 MB).

**الصيغة:** `.mlem` (حاوية نموذج مضغوطة/مسلسلة)، مع بيانات وصفية مركزية في
`MLModels/model_metadata.json` تصف: الإدخالات/المخرجات (tensor shape)، الصيغ
المتاحة (ONNX/CoreML)، شروط الجهاز، وحدة التحميل، وUUID.

**57 نموذجاً موزعة على 17 وحدة:**

| الوحدة | العدد | الاستخدام |
|---|---:|---|
| `AutoCaptioning` | 16 | نسخ تلقائي/ترجمة (eolnet) لكل لغة |
| `AdditionalMLModels` | 12 | تضمينات نصية/بصرية (AdobeOne B16) |
| `FastMask` | 9 | عزلات/أقنعة سريعة |
| `Speech Support` | 4 | wav2vec، VAD، كشف اللغة، إزالة حشو |
| `ImageInpainting` | 2 | إصلاح/ملء |
| `MultilingualLipSync` | 2 | مزامنة شفاه |
| `OpticalFlow` | 2 | تدفق بصري (للتثبيت/الحركة البطيئة) |
| نماذج مفردة | 10 | RetinaFace، Salicon، SemanticAutoTone، ShotCutDetection، BodyTracker، FaceParsing، EnhanceSpeech، SweetTalk، AudioCategorization |

**دعم اللغات في النسخ التلقائي:** 18 لغة في
`AutoTranscription/SupportedLanguages.json` (en, en-GB, cmn-hans, cmn-hant,
zh-hk, es, de, fr, ja, pt, ko, it, ru, hi, nb, sv, da, nl) مع ربط كل لغة
بـ« locales التطبيق». و`ESLLanguagePacks.json` يحدد 16 حزمة لغة قابلة للتنزيل
(version 2.1.6).

**مسار النسخ:** `MCSpeechToText.dll` + `dvacaptioning.dll` +
`ImporterSyntheticTranscript.prm` + `ImporterSyntheticCaption.prm` +
`AutoCaptioningAssets/` + `Dictionaries/` + `BertTokenizer/vocab.txt`.

## 4. الصوت

| المكوّن | الوظيفة |
|---|---|
| `essentialsound(.ui)` | لوحة Essential Sound وقواعد التصنيف |
| `dvaaudiotoolkit`, `audioprocessinglibrary` | معالجة/قياس |
| `AudioRenderer` | خلط وتصدير |
| `dvaaudiofilters*` | فلاتر DVA (EQ، ضغط، ضجيج...) |
| `dvaaudiopluginhost` + `AudioFilterHost` | استضافة VST3/AU |
| `essentialsound` + `Lumetri` | تكامل الصوت/اللون |
| `MCSpeechToText` | تحويل الكلام إلى نص |

## 5. التحليل البصري والحسّي

- `OpticalFlow.dll` + `TimeCarving.dll` + `dvamlprocessing` = تدفق بصري،
  إعادة توقيت، Motion Blur.
- `SaliconSaliency` + `AutoReframe` (عبر `autoReframeSequence`) = إعادة تأطير
  ذكية تعتمد خريطة بروز.
- `RetinaFace` + `BodyTracker` + `FaceParsing` = تتبّع/تجزئة.
- `EnhanceSpeech` + `SweetTalk` + `MultilingualLipSync` = تحسين كلام/مزامنة.
- `ShotCutDetection` = تقسيم مشاهد تلقائي.

## 6. الألوان

`LUTEngine` + `LUTManager` + `ColorSpaceConverter` + `ToneMapEngine` +
`ACES/OCIO` + `Lumetri/*` + `dvaaccelerate`. دعم HDR/ACES عبر OCIO 1.2
وتحوّلات `ACEScct/ACEScc → linear` (63 ‎.spi1d‎). هذا يفسّر وجود
`autoToneMapEnabled` و`autoInputGamutCompressionEnabled` في واجهة السكربت.

## 7. النص والعناوين

`TXT.dll` (6.9 MB) + `TitleCG` + `TitleLayout` + `TitleRenderer` +
`dvatypekit` + `TextProcessing` + `typesupport` (خرائط Unicode وخطوط) +
`Dictionaries`. الجيل الحالي يبني العناوين كـ«رسوم بيانية» (`.mogrt`) بدل
`Title` القديم، لكن `TitleCG` ما زال موجوداً للتوافق.
