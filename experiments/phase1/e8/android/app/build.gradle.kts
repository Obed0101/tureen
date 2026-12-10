plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "tureen.e8"
    compileSdk = 35
    (findProperty("e8.ndk") as String?)?.let { ndkVersion = it }

    defaultConfig {
        applicationId = "tureen.e8"
        minSdk = 26
        targetSdk = 35
        versionCode = 1
        versionName = "0.0.0"
        ndk { abiFilters += listOf("arm64-v8a", "x86_64") }
    }

    // One flavor per candidate core; run.sh copies each core's libraries to
    // src/<flavor>/jniLibs/<abi>/libtureen_core.so in a work copy.
    flavorDimensions += "core"
    productFlavors {
        create("zig") {
            dimension = "core"
            applicationIdSuffix = ".zig"
        }
        create("rust") {
            dimension = "core"
            applicationIdSuffix = ".rust"
        }
    }

    buildTypes {
        getByName("release") {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            // Throwaway debug key generated on the builder; not for distribution.
            signingConfig = signingConfigs.getByName("debug")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
}

dependencies {
    implementation("androidx.webkit:webkit:1.12.1")
}
