#include <windows.h>
#include <commdlg.h>   // GetOpenFileNameW
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <regex>
#include <stdexcept>
#include <filesystem>
#include <opencv2/opencv.hpp>

static const char* WINDOW_NAME = "Depth Viewer";

// ---------- Windows file-open dialog ----------
static std::filesystem::path openFileDialogNpy() {
    wchar_t fileBuf[MAX_PATH]{ 0 };
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = nullptr;
    const wchar_t* filter = L"NumPy NPY (*.npy)\0*.npy\0All Files (*.*)\0*.*\0\0";
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) return std::filesystem::path(fileBuf);
    return {};
}

// ---------- Minimal .npy loader: float32, C-order, 2D ----------
static cv::Mat load_npy_float32_2d(const std::filesystem::path& path, size_t& H, size_t& W) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("Cannot open: " + path.string());

    char magic[6]; f.read(magic, 6);
    if (std::string(magic, 6) != "\x93NUMPY") throw std::runtime_error("Not a .npy file");

    uint8_t ver[2]; f.read(reinterpret_cast<char*>(ver), 2);
    uint16_t hlen16 = 0;
    if (ver[0] == 1) { f.read(reinterpret_cast<char*>(&hlen16), 2); }
    else {
        uint32_t hlen32 = 0; f.read(reinterpret_cast<char*>(&hlen32), 4);
        hlen16 = static_cast<uint16_t>(hlen32);
    }

    std::string header(hlen16, '\0'); f.read(&header[0], hlen16);

    std::smatch m;
    std::regex r_descr(R"(\'descr\':\s*\'([^']+)\')");
    std::regex r_fort(R"(\'fortran_order\':\s*(False|True))");
    std::regex r_shape(R"(\'shape\':\s*\((\s*\d+\s*),(\s*\d+\s*)\))");

    if (!std::regex_search(header, m, r_descr))  throw std::runtime_error("descr not found");
    if (m[1].str().find("f4") == std::string::npos) throw std::runtime_error("Only float32 supported");
    if (!std::regex_search(header, m, r_fort))   throw std::runtime_error("fortran_order not found");
    if (m[1] == "True")                           throw std::runtime_error("Fortran order not supported");
    if (!std::regex_search(header, m, r_shape))  throw std::runtime_error("shape not found");

    H = static_cast<size_t>(std::stoul(m[1]));  // rows
    W = static_cast<size_t>(std::stoul(m[2]));  // cols

    const size_t count = H * W;
    std::vector<float> buf(count);
    f.read(reinterpret_cast<char*>(buf.data()), count * sizeof(float));
    if (!f) throw std::runtime_error("Unexpected EOF");

    cv::Mat depth((int)H, (int)W, CV_32F);
    std::memcpy(depth.data, buf.data(), count * sizeof(float));
    return depth;
}

// ---------- Depth visualization ----------
static void visualizeDepth(const cv::Mat& depthM, cv::Mat& gray8, cv::Mat& color,
    float maxMeters = 5.0f, bool autoMinMax = false) {
    CV_Assert(depthM.type() == CV_32F);
    cv::Mat valid = depthM.clone();
    for (int r = 0; r < valid.rows; ++r) {
        float* row = valid.ptr<float>(r);
        for (int c = 0; c < valid.cols; ++c) {
            float v = row[c];
            if (!(v > 0.0f) || !std::isfinite(v)) row[c] = 0.0f; // invalid -> 0
        }
    }
    double vmin = 0.0, vmax = maxMeters;
    if (autoMinMax) {
        double minv = 0, maxv = 0;
        cv::minMaxLoc(valid, &minv, &maxv);
        if (maxv <= 0.0) maxv = 1.0;
        vmin = 0.0; vmax = maxv;
    }
    cv::Mat norm32; valid.convertTo(norm32, CV_32F, 255.0 / (vmax - vmin), -255.0 * vmin / (vmax - vmin));
    cv::Mat clipped; cv::threshold(norm32, clipped, 255.0, 255.0, cv::THRESH_TRUNC);
    cv::threshold(clipped, clipped, 0.0, 0.0, cv::THRESH_TOZERO);
    clipped.convertTo(gray8, CV_8U);
    cv::applyColorMap(gray8, color, cv::COLORMAP_JET);
}

// ---------- Mouse click state ----------
struct ViewerState {
    cv::Mat depthM;                 // CV_32F meters
    cv::Point lastClick{ -1,-1 };
    float     lastValueM = 0.0f;
    bool      hasValue = false;
};

static void onMouse(int event, int x, int y, int /*flags*/, void* userdata) {
    if (event != cv::EVENT_LBUTTONDOWN) return;
    ViewerState* st = reinterpret_cast<ViewerState*>(userdata);
    if (!st || st->depthM.empty()) return;
    if (x < 0 || y < 0 || x >= st->depthM.cols || y >= st->depthM.rows) return;

    float v = st->depthM.at<float>(y, x);
    st->lastClick = { x,y };
    if (std::isfinite(v) && v > 0.0f) {
        st->lastValueM = v;
        st->hasValue = true;
        std::cout << "Click (" << x << "," << y << ") depth = " << v << " m\n";
    }
    else {
        st->hasValue = false;
        std::cout << "Click (" << x << "," << y << ") depth = INVALID\n";
    }
}

// ---------- Draw overlay box with text ----------
static void drawLabel(cv::Mat& img, const std::string& text, cv::Point org) {
    int font = cv::FONT_HERSHEY_SIMPLEX;
    double scale = 0.5;
    int thickness = 1;
    int baseline = 0;
    cv::Size sz = cv::getTextSize(text, font, scale, thickness, &baseline);
    cv::Rect box(org + cv::Point(0, -sz.height - 6), sz + cv::Size(10, 10));
    box &= cv::Rect(0, 0, img.cols, img.rows);
    cv::rectangle(img, box, cv::Scalar(0, 0, 0), cv::FILLED);
    cv::putText(img, text, org + cv::Point(5, -5), font, scale, cv::Scalar(255, 255, 255), thickness, cv::LINE_AA);
}

int wmain(int, wchar_t**)
{
    try {
        // 1) 选择 .npy
        std::filesystem::path npyPath = openFileDialogNpy();
        if (npyPath.empty()) { std::wcout << L"[Info] Canceled.\n"; return 0; }
        std::wcout << L"[OK] Selected: " << npyPath.wstring() << L"\n";

        // 2) 读取
        size_t H = 0, W = 0;
        cv::Mat depthM = load_npy_float32_2d(npyPath, H, W);
        std::cout << "Loaded shape=" << H << "x" << W << " (float32 meters)\n";

        // 3) 统计范围
        cv::Mat mask = (depthM > 0) & (depthM == depthM) & (depthM != std::numeric_limits<float>::infinity());
        double dmin = 0, dmax = 0;
        if (cv::countNonZero(mask) > 0) cv::minMaxLoc(depthM, &dmin, &dmax, nullptr, nullptr, mask);
        std::cout << "Valid depth range: [" << dmin << ", " << dmax << "] m\n";

        // 4) 状态 & 回调
        ViewerState state; state.depthM = depthM;
        bool autoMinMax = false, grayOnly = false;
        float maxM = 5.0f;

        cv::namedWindow(WINDOW_NAME, cv::WINDOW_NORMAL);
        cv::setMouseCallback(WINDOW_NAME, onMouse, &state);

        std::cout << "Keys: +/- maxMeters, a=autoMinMax, g=gray/color, q/Esc=quit;  Left click to probe depth\n";

        // 5) 渲染循环
        while (true) {
            cv::Mat gray, color; visualizeDepth(depthM, gray, color, maxM, autoMinMax);
            cv::Mat frame = grayOnly ? gray : color;

            // 画点击十字和文字
            if (state.lastClick.x >= 0) {
                cv::drawMarker(frame, state.lastClick, cv::Scalar(255, 255, 255), cv::MARKER_CROSS, 12, 1, cv::LINE_AA);
                std::string txt;
                if (state.hasValue) {
                    char buf[128];
                    std::snprintf(buf, sizeof(buf), "(%d,%d)  %.3f m", state.lastClick.x, state.lastClick.y, state.lastValueM);
                    txt = buf;
                }
                else {
                    char buf[128];
                    std::snprintf(buf, sizeof(buf), "(%d,%d)  INVALID", state.lastClick.x, state.lastClick.y);
                    txt = buf;
                }
                cv::Point org = state.lastClick + cv::Point(10, -10);
                org.x = std::min(std::max(org.x, 10), frame.cols - 10);
                org.y = std::min(std::max(org.y, 20), frame.rows - 10);
                drawLabel(frame, txt, org);
            }

            cv::imshow(WINDOW_NAME, frame);
            int k = cv::waitKey(30);
            if (k == 'q' || k == 27) break;
            if (k == '+' || k == '=') { maxM *= 1.1f; if (maxM < 0.1f) maxM = 0.1f; std::cout << "maxMeters=" << maxM << "\n"; }
            if (k == '-' || k == '_') { maxM /= 1.1f; if (maxM < 0.1f) maxM = 0.1f; std::cout << "maxMeters=" << maxM << "\n"; }
            if (k == 'a' || k == 'A') { autoMinMax = !autoMinMax; std::cout << "autoMinMax=" << autoMinMax << "\n"; }
            if (k == 'g' || k == 'G') { grayOnly = !grayOnly;   std::cout << "grayOnly=" << grayOnly << "\n"; }
        }
    }
    catch (const std::exception& e) {
        std::cerr << "[ERR] " << e.what() << "\n";
        return 1;
    }
    return 0;
}
