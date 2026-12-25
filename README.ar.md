# RGBDS

[RGBDS](https://github.com/gbdev/rgbds) (Rednex Game Boy Development System) هو
حزمة مجمّع/رابط مجانية لـ Game Boy و Game Boy Color.

يتكون من أربع أدوات:

- **RGBASM:** المجمّع
- **RGBLINK:** الرابط
- **RGBFIX:** مصحح رأس/التحقق من ROM
- **RGBGFX:** محول الرسومات من PNG إلى Game Boy

## التوثيق

[التوثيق الكامل](https://rgbds.gbdev.io/docs/) متاح عبر الإنترنت،
بما في ذلك [سجل التطوير](https://rgbds.gbdev.io/docs/rgbds.7) و
[سجل الإصدارات](https://rgbds.gbdev.io/versions)، تم إنشاؤه من صفحات الدليل
في هذا المستودع.

الكود المصدري لموقع التوثيق متاح في مستودع
[rgbds-www](https://github.com/gbdev/rgbds-www).

## المجتمع

إذا كانت لديك أسئلة حول كود RGBDS أو تنظيمه، يمكنك الاتصال
بالمشرفين على [خادم GBDev Discord](https://discord.gg/RjJKA8wrD4) أو
[قنوات المجتمع الأخرى](https://gbdev.io/chat)، أو عبر البريد الإلكتروني على
`rgbds at gbdev dot io`.

إذا كنت ترغب في المساعدة في صيانة RGBDS، يرجى قراءة [دليل المساهمة](/docs/CONTRIBUTING.md).

## التثبيت

[تعليمات التثبيت الخاصة بكل منصة](https://rgbds.gbdev.io/install/)
متاحة عبر الإنترنت. لـ[البناء من المصدر](https://rgbds.gbdev.io/install/source)
باستخدام `make` أو `cmake`، باختصار:

```sh
make
sudo make install
```

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build
```

يدعم كلا نظامي البناء بادئة (على سبيل المثال للتثبيت في دليل محدد)
ولاحقة (على سبيل المثال لإضافة رقم الإصدار أو معرف الالتزام):

```sh
make
sudo make install PREFIX=install_dir/ SUFFIX=-$(git rev-parse --short HEAD)
```

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSUFFIX=-$(git rev-parse --short HEAD)
cmake --build build
cmake --install build --prefix install_dir
```

على Windows، يجب أن تتضمن أي `SUFFIX` الامتداد `.exe`.
