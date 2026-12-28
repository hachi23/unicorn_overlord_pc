// SPDX-License-Identifier: GPL-2.0-or-later
plugins {
    id("com.android.application")
}

android {
    namespace = "com.vwport.unicornoverlord"
    compileSdk = 36

    defaultConfig {
        applicationId = "com.vwport.unicornoverlord"
        minSdk = 31
        targetSdk = 34
        versionCode = 34
        versionName = "1.7.0-arm64-adreno-experimental-pre32"
        val abiList = ((findProperty("vwAbis") as String?) ?: "arm64-v8a").split(",")
        ndk {
            abiFilters += abiList
        }
    }

    packaging {
        jniLibs {
            useLegacyPackaging = true
            keepDebugSymbols += "**/*.so"
        }
    }

    buildTypes {
        getByName("release") {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("debug")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}
