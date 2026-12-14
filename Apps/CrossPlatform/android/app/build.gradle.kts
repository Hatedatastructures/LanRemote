plugins {
    id("com.android.application")
    // The Flutter Gradle Plugin must be applied after the Android and Kotlin Gradle plugins.
    id("dev.flutter.flutter-gradle-plugin")
}

android {
    namespace = "org.lanremote.lanremote"
    compileSdk = 36
    ndkVersion = providers.environmentVariable("LR_ANDROID_NDK_VERSION").orElse("27.0.12077973").get()

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    defaultConfig {
        applicationId = "org.lanremote.lanremote"
        // You can update the following values to match your application needs.
        // For more information, see: https://flutter.dev/to/review-gradle-config.
        minSdk = flutter.minSdkVersion
        targetSdk = flutter.targetSdkVersion
        // Uses the version code from pubspec.yaml. When using split APKs, 1000 * ABI_VERSION
        // is added automatically by Flutter. (https://developer.android.com/studio/build/configure-apk-splits#configure-APK-versions)
        // You can force using the value of versionCode by specifying the `-P force-version-code-ignoring-abi=true`
        // flag during build.
        versionCode = flutter.versionCode
        versionName = flutter.versionName
    }

    val releaseStore = providers.environmentVariable("LR_ANDROID_KEYSTORE")
    buildTypes.getByName("debug") {
        applicationIdSuffix = ".dev"
        versionNameSuffix = "-dev"
    }
    buildTypes.getByName("profile") {
        applicationIdSuffix = ".dev"
        versionNameSuffix = "-aot"
    }
    if (releaseStore.isPresent) {
        signingConfigs.create("distribution") {
            storeFile = file(releaseStore.get())
            storePassword = providers.environmentVariable("LR_ANDROID_STORE_PASSWORD").get()
            keyAlias = providers.environmentVariable("LR_ANDROID_KEY_ALIAS").get()
            keyPassword = providers.environmentVariable("LR_ANDROID_KEY_PASSWORD").get()
        }
        buildTypes.getByName("release").signingConfig = signingConfigs.getByName("distribution")
    } else {
        // 未配置正式签名密钥（如开源 CI 自动构建）时回退至 debug 签名，确保产物 APK 可直接安装体验。
        buildTypes.getByName("release").signingConfig = signingConfigs.getByName("debug")
    }
}

kotlin {
    compilerOptions {
        jvmTarget = org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17
    }
}

flutter {
    source = "../.."
}
