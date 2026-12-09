#include "firmware_https.h"
#include "log.h"
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>
#include <memory>
#include <vector>

#if defined(__APPLE__)
#include <Security/Security.h>
#elif defined(_WIN32)
#include <windows.h>
#include <wincrypt.h>
#endif

namespace mobsya {
#if defined(__APPLE__) || defined(_WIN32)
namespace {
#if defined(__APPLE__)
template <typename T>
using cf_ptr = std::unique_ptr<std::remove_pointer_t<T>, decltype(&CFRelease)>;

bool platform_trust(const char* host, const std::vector<std::vector<unsigned char>>& chain) {
    cf_ptr<CFMutableArrayRef> certs(CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks), CFRelease);
    if(!certs) return false;
    for(const auto& bytes : chain) {
        cf_ptr<CFDataRef> data(CFDataCreate(nullptr, bytes.data(), bytes.size()), CFRelease);
        if(!data) return false;
        cf_ptr<SecCertificateRef> cert(SecCertificateCreateWithData(nullptr, data.get()), CFRelease);
        if(!cert) return false;
        CFArrayAppendValue(certs.get(), cert.get());
    }

    cf_ptr<CFStringRef> name(CFStringCreateWithCString(nullptr, host, kCFStringEncodingASCII), CFRelease);
    if(!name) return false;
    cf_ptr<SecPolicyRef> policy(SecPolicyCreateSSL(true, name.get()), CFRelease);
    SecTrustRef raw = nullptr;
    if(!policy || SecTrustCreateWithCertificates(certs.get(), policy.get(), &raw) != errSecSuccess) return false;
    cf_ptr<SecTrustRef> trust(raw, CFRelease);
    if(SecTrustSetNetworkFetchAllowed(trust.get(), false) != errSecSuccess) return false;
    CFErrorRef error = nullptr;
    if(SecTrustEvaluateWithError(trust.get(), &error)) return true;
    cf_ptr<CFErrorRef> reason(error, CFRelease);
    if(reason) mLogWarn("macOS rejected the firmware certificate (Security error {})", CFErrorGetCode(reason.get()));
    return false;
}
#else
bool platform_trust(const char* host, const std::vector<std::vector<unsigned char>>& chain) {
    // Present peer intermediates as an additional store, never as trusted roots.
    auto close_store = [](HCERTSTORE s) { CertCloseStore(s, 0); };
    std::unique_ptr<void, decltype(close_store)> store(
        CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr), close_store);
    if(!store) return false;

    std::unique_ptr<const CERT_CONTEXT, decltype(&CertFreeCertificateContext)> leaf(
        CertCreateCertificateContext(X509_ASN_ENCODING, chain.front().data(), static_cast<DWORD>(chain.front().size())),
        CertFreeCertificateContext);
    if(!leaf) return false;
    for(size_t i = 1; i < chain.size(); ++i) {
        if(!CertAddEncodedCertificateToStore(store.get(), X509_ASN_ENCODING, chain[i].data(),
                                            static_cast<DWORD>(chain[i].size()), CERT_STORE_ADD_ALWAYS, nullptr))
            return false;
    }

    CERT_CHAIN_PARA params{};
    params.cbSize = sizeof(params);
    LPSTR usage = const_cast<LPSTR>(szOID_PKIX_KP_SERVER_AUTH);
    params.RequestedUsage.Usage.cUsageIdentifier = 1;
    params.RequestedUsage.Usage.rgpszUsageIdentifier = &usage;
    PCCERT_CHAIN_CONTEXT raw = nullptr;
    if(!CertGetCertificateChain(nullptr, leaf.get(), nullptr, store.get(), &params,
                                CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL, nullptr, &raw)) return false;
    std::unique_ptr<const CERT_CHAIN_CONTEXT, decltype(&CertFreeCertificateChain)> verified(raw, CertFreeCertificateChain);
    std::string ascii(host);
    std::wstring name(ascii.begin(), ascii.end());
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA extra{};
    extra.cbSize = sizeof(extra);
    extra.dwAuthType = AUTHTYPE_SERVER;
    extra.pwszServerName = name.data();
    CERT_CHAIN_POLICY_PARA policy{};
    policy.cbSize = sizeof(policy);
    policy.pvExtraPolicyPara = &extra;
    CERT_CHAIN_POLICY_STATUS status{};
    status.cbSize = sizeof(status);
    if(!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, verified.get(), &policy, &status)) return false;
    if(status.dwError) mLogWarn("Windows rejected the firmware certificate (trust error {:#x})", status.dwError);
    return status.dwError == 0;
}
#endif

int verify_peer(X509_STORE_CTX* ctx, void*) noexcept {
    try {
        auto ssl = static_cast<SSL*>(X509_STORE_CTX_get_ex_data(ctx, SSL_get_ex_data_X509_STORE_CTX_idx()));
        auto host = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
        std::vector<std::vector<unsigned char>> chain;
        auto append = [&chain](X509* cert) {
            int len = i2d_X509(cert, nullptr);
            if(len <= 0) return false;
            auto out = chain.emplace_back(len).data();
            return i2d_X509(cert, &out) == len;
        };
        auto leaf = X509_STORE_CTX_get0_cert(ctx);
        auto peers = X509_STORE_CTX_get0_untrusted(ctx);
        bool valid = host && leaf && append(leaf);
        for(int i = 0; valid && i < sk_X509_num(peers); ++i) {
            auto cert = sk_X509_value(peers, i);
            if(X509_cmp(leaf, cert) != 0) valid = append(cert);
        }
        if(valid && platform_trust(host, chain)) return 1;
    } catch(...) {
        // Never unwind through OpenSSL's C callback.
    }
    X509_STORE_CTX_set_error(ctx, X509_V_ERR_CERT_REJECTED);
    return 0;
}
}  // namespace
#endif

void configure_firmware_trust(boost::asio::ssl::context& tls) {
    tls.set_verify_mode(boost::asio::ssl::verify_peer);
#if defined(__APPLE__) || defined(_WIN32)
    SSL_CTX_set_cert_verify_callback(tls.native_handle(), verify_peer, nullptr);
#else
    // Our static OpenSSL has a private installation prefix. Use the distro's roots.
    tls.add_verify_path("/etc/ssl/certs");
#endif
}
}  // namespace mobsya
