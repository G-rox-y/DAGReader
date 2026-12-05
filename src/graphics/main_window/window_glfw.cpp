#include "window.hpp"


void Window::initGLFW()
{
    spdlog::info("GLFW version: {}.{}.{}", GLFW_VERSION_MAJOR, GLFW_VERSION_MINOR, GLFW_VERSION_REVISION);

    // init glfw library
    if (!glfwInit()){
        spdlog::error("GLFW init failed!");
        throw std::runtime_error("GLFW init failed!");
    }

    // add window hints
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_TRUE);
#ifdef BACKEND_WAYLAND
    // glfwWindowHintString(GLFW_WAYLAND_APP_ID, "DAGReader"); bump to GLFW 3.4+ for this (expect nfd debugging)
#elif defined(BACKEND_X11)
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "DAGReader");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "DAGReader");
#endif
    // create the window
    m_window = glfwCreateWindow(m_w_width, m_w_height, "DAGReader", NULL, NULL);
    if (!m_window) [[unlikely]] {
        spdlog::error("Window init failed!");
        glfwTerminate();
        throw std::runtime_error("Window init failed!");
    }

    glfwSetInputMode(m_window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);

    // set icon
    glfwSetWindowIcon(m_window, 0, NULL); // TODO: make an icon
}

void Window::setGLFWCallbacks()
{
    // create a structure for data passthrough in callbacks
    static struct CallbackData {
        int* p_w_width;
        int* p_w_height;
        int* p_fb_width;
        int* p_fb_height;
        bool* cam_recalc;
        infoExchange* channel;
        Window* self;
    } callbackData;
    callbackData.p_w_width = &m_w_width;
    callbackData.p_w_height = &m_w_height;
    callbackData.p_fb_width = &m_fb_width;
    callbackData.p_fb_height = &m_fb_height;
    callbackData.channel = channel;
    callbackData.self = this;
    glfwSetWindowUserPointer(m_window, &callbackData);

    // set resize actions
    glfwSetWindowSizeCallback(m_window, [](GLFWwindow* window, int width, int height){
        CallbackData* data = static_cast<CallbackData*>(glfwGetWindowUserPointer(window));
        *data->p_w_width = width;
        *data->p_w_height = height;
    });
    glfwSetFramebufferSizeCallback(m_window, [](GLFWwindow* window, int width, int height){
        CallbackData* data = static_cast<CallbackData*>(glfwGetWindowUserPointer(window));
        *data->p_fb_width = width;
        *data->p_fb_height = height;
        data->channel->cam->shouldRecalc();
        // mark swapchain for recreation; handled at top of next loop iteration
        data->self->m_extent.width = 0;
    });

    // key callback
    glfwSetKeyCallback(m_window, [](GLFWwindow* window, int key, int scancode, int action, int mods){
        // check if ImGui wants keyboard input and if yes dont use it
        ImGui_ImplGlfw_KeyCallback(window, key, scancode, action, mods);
        ImGuiIO& io = ImGui::GetIO();
        if (io.WantCaptureKeyboard) return;

        CallbackData* data = static_cast<CallbackData*>(glfwGetWindowUserPointer(window));
        if (key == GLFW_KEY_H && action == GLFW_RELEASE)
            data->channel->controls_window_toggled.store(!data->channel->controls_window_toggled.load());
        if (key == GLFW_KEY_X && action == GLFW_RELEASE)
            data->channel->selection_mode.store(!data->channel->selection_mode.load());
        if (key == GLFW_KEY_R && action == GLFW_RELEASE)
            data->channel->cam->resetView();
        if (key == GLFW_KEY_U && action == GLFW_RELEASE){
            data->channel->renderer->clearGroup(-3); // hardcoded this identity cuz lambda shit
            data->channel->addControllerTask(tasks::REFRESH_GRAPH);
        }
        if (key == GLFW_KEY_F && action == GLFW_RELEASE){
            if (auto res = data->channel->renderer->getGroupOrbitData(-3)){
                auto [pos, d] = res.value();
                data->channel->cam->engageOrbit(pos, d*2);
                data->channel->cam->disengageOrbit();
                data->channel->cam->shouldRecalc();
            }
            // ^ a hacky way to go about this, but i dont feel like implementing a function just for this
        }
    });

    // lmb callback
    glfwSetMouseButtonCallback(m_window, [](GLFWwindow* window, int button, int action, int mods){
        ImGui_ImplGlfw_MouseButtonCallback(window, button, action, mods);
        if (ImGui::GetIO().WantCaptureMouse) return;

        if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_RELEASE) {
            CallbackData* data = static_cast<CallbackData*>(glfwGetWindowUserPointer(window));
            if (data->channel->selection_mode.load())
                if(data->channel->renderer->addMouseSelectionToGroup(groups::SELECTION))
                    data->channel->addControllerTask(tasks::REFRESH_GRAPH);
        }
    });

    // fetch framebuffer dimensions
    glfwGetFramebufferSize(m_window, &m_fb_width, &m_fb_height);

}

void Window::manageGLFWInputs()
{
    if (ImGui::GetIO().WantCaptureKeyboard) return;

    auto keyDown = [this](int key) { return glfwGetKey(m_window, key) == GLFW_PRESS; };

    bool moveFast = keyDown(GLFW_KEY_LEFT_SHIFT);

    bool moveUp = keyDown(GLFW_KEY_SPACE), moveLeft = keyDown(GLFW_KEY_A), moveDown = keyDown(GLFW_KEY_C);
    bool moveRight = keyDown(GLFW_KEY_D), moveIn = keyDown(GLFW_KEY_W), moveOut = keyDown(GLFW_KEY_S);

    if (moveUp || moveLeft || moveDown || moveRight || moveIn || moveOut)
        channel->cam->move(moveUp, moveLeft, moveDown, moveRight, moveIn, moveOut, moveFast);

    bool rotUp = keyDown(GLFW_KEY_UP), rotLeft = keyDown(GLFW_KEY_LEFT), rotDown = keyDown(GLFW_KEY_DOWN);
    bool rotRight = keyDown(GLFW_KEY_RIGHT), yawCw = keyDown(GLFW_KEY_E), yawCcw = keyDown(GLFW_KEY_Q);

    if (rotUp || rotLeft || rotDown || rotRight || yawCw || yawCcw)
        channel->cam->rotate(rotUp, rotLeft, rotDown, rotRight, yawCw, yawCcw, moveFast);

    bool scaleIn = keyDown(GLFW_KEY_I), scaleOut = keyDown(GLFW_KEY_O);

    if (scaleIn || scaleOut)
        channel->cam->scale(scaleIn, scaleOut);

    // Other keys added as GLFW callbacks

    // mouse inverse projection stuff
    double mouse_xpos, mouse_ypos;
    glfwGetCursorPos(m_window, &mouse_xpos, &mouse_ypos);
    mouse_xpos = 2.0 * mouse_xpos / static_cast<double>(m_fb_width) - 1.0;
    mouse_ypos = -2.0 * mouse_ypos / static_cast<double>(m_fb_height) + 1.0;
    glm::mat4 invMVP = glm::inverse(channel->cam->getMat());
    glm::vec4 mouseNear = invMVP * glm::vec4(mouse_xpos, mouse_ypos, -1.0, 1.0);
    glm::vec4 mouseFar = invMVP * glm::vec4(mouse_xpos, mouse_ypos, 1.0, 1.0);
    mouseNear /= mouseNear.w; mouseFar /= mouseFar.w;
    channel->renderer->setMouseNear(glm::vec3(mouseNear));
    channel->renderer->setMouseFar(glm::vec3(mouseFar));
}

