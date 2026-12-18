// 顶层构建文件。插件版本在这里声明、在 app 模块里 apply。
//
// ⚠ 需要实测确认：这些版本号对应 2024 年前后的工具链。
//   如果你的 Android Studio 版本较新，Gradle 可能要求更高的 AGP 版本 ——
//   报错时会明确告诉你需要哪个版本，照着改即可。
plugins {
    id("com.android.application") version "8.5.2" apply false
    id("org.jetbrains.kotlin.android") version "1.9.24" apply false
}
