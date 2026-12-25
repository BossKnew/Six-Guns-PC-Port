#include "platform.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

namespace sg {
u64 elapsedRealtimeMs() {
    ULONGLONG ticks{};
    QueryInterruptTimePrecise(&ticks);
    return ticks/10000;
}
// Implement Java Cipher.doFinal for AES/GCM/NoPadding, including tag verification.
string gcmOpen(string_view key,string_view nonce,string_view input,string_view aad) {
    require((key.size()==16 || key.size()==24 || key.size()==32) && nonce.size()==12 &&
            input.size()>=16 && input.size()<=64ull<<20 && aad.size()<=64ull<<20,"bad AES-GCM arguments");
    auto ptr=[](string_view s){return reinterpret_cast<PUCHAR>(const_cast<char*>(s.data()));};
    string plain(input.size()-16,'\0');
    BCRYPT_ALG_HANDLE alg{};
    BCRYPT_KEY_HANDLE h{};
    require(!BCryptOpenAlgorithmProvider(&alg,BCRYPT_AES_ALGORITHM,nullptr,0),"AES provider");
    auto status=BCryptSetProperty(alg,BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),sizeof(BCRYPT_CHAIN_MODE_GCM),0);
    if(!status) status=BCryptGenerateSymmetricKey(alg,&h,nullptr,0,ptr(key),ULONG(key.size()),0);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce=ptr(nonce);info.cbNonce=ULONG(nonce.size());
    info.pbTag=ptr(input.substr(plain.size()));info.cbTag=16;
    if(!aad.empty()){info.pbAuthData=ptr(aad);info.cbAuthData=ULONG(aad.size());}
    ULONG written=0;
    if(!status) status=BCryptDecrypt(h,ptr(input),ULONG(plain.size()),&info,nullptr,0,
        reinterpret_cast<PUCHAR>(plain.data()),ULONG(plain.size()),&written,0);
    if(h) BCryptDestroyKey(h);
    BCryptCloseAlgorithmProvider(alg,0);
    if(status || written!=plain.size()) {
        SecureZeroMemory(plain.data(),plain.size());
        throw std::runtime_error("AES-GCM authentication failed");
    }
    return plain;
}
bool verifyRsaSha256(string_view x509,string_view message,string_view signature) {
    require(!x509.empty() && x509.size()<=8192 && signature.size()<=1024 && message.size()<=64ull<<20,
            "invalid RSA verification arguments");
    CERT_PUBLIC_KEY_INFO* info=nullptr;
    DWORD infoSize=0;
    require(CryptDecodeObjectEx(X509_ASN_ENCODING,X509_PUBLIC_KEY_INFO,
        reinterpret_cast<const BYTE*>(x509.data()),DWORD(x509.size()),CRYPT_DECODE_ALLOC_FLAG,nullptr,
        &info,&infoSize)!=0,"X.509 SubjectPublicKeyInfo rejected");
    BCRYPT_KEY_HANDLE key=nullptr;
    const auto imported=CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING,info,0,nullptr,&key);
    LocalFree(info);
    require(imported!=0,"RSA public key import failed");
    BCRYPT_ALG_HANDLE alg{};
    u8 digest[32]{};
    auto rc=BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0);
    if(rc==0) {
        rc=BCryptHash(alg,nullptr,0,reinterpret_cast<PUCHAR>(const_cast<char*>(message.data())),
                      ULONG(message.size()),digest,32);
        BCryptCloseAlgorithmProvider(alg,0);
    }
    BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
    if(rc==0) rc=BCryptVerifySignature(key,&padding,digest,32,
        reinterpret_cast<PUCHAR>(const_cast<char*>(signature.data())),ULONG(signature.size()),BCRYPT_PAD_PKCS1);
    BCryptDestroyKey(key);
    if(static_cast<u32>(rc)==0xc000a000u) return false;
    require(rc==0,"SHA256withRSA provider error");
    return true;
}
}
