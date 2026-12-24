import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// Release signing key: kept outside the repository, see docs/building.md. Without it the debug key is used.
val signingProps = Properties().apply {
    val path = System.getenv("SM_SIGNING_PROPERTIES") ?: "${System.getProperty("user.home")}/.screenmanager/signing.properties"
    file(path).takeIf { it.isFile }?.inputStream()?.use { load(it) }
}
val hasReleaseKey = signingProps.getProperty("storeFile")?.let { file(it).isFile } == true

android {
    namespace = "app.screenmanager"
    compileSdk = 36

    defaultConfig {
        applicationId = "app.screenmanager"
        minSdk = 30
        targetSdk = 35
        versionCode = 2
        versionName = "1.1.0"
    }

    signingConfigs {
        if (hasReleaseKey) create("release") {
            storeFile = file(signingProps.getProperty("storeFile"))
            storePassword = signingProps.getProperty("storePassword")
            keyAlias = signingProps.getProperty("keyAlias")
            keyPassword = signingProps.getProperty("keyPassword")
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            if (!hasReleaseKey) logger.warn("ScreenManager: no release key, signing with the debug key")
            signingConfig = signingConfigs.getByName(if (hasReleaseKey) "release" else "debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    // Golden protocol vectors are shared with the PC tests.
    sourceSets["test"].resources.srcDir("../../protocol/testvectors")
}

kotlin {
    compilerOptions { jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17) }
}

dependencies {
    // No AndroidX: the app is one Activity on the platform API, small and fast to start.
    testImplementation("junit:junit:4.13.2")
}
