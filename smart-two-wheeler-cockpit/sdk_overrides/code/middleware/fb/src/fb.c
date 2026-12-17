#include "fb.h"

#include <stddef.h>
#include <string.h>

#include "im_check.h"
#include "os/mutex.h"

struct fb_handle {
    fb_device_t *device;
    bool is_open;
};

static fb_handle_t s_fb;
static mutex_t s_fb_lock = __MUTEX_INITIALIZER(s_fb_lock);

static error_code_t fb_validate_open_handle(fb_handle_t *handle)
{
    if (s_fb.device == NULL) {
        return IM_ERR_NOT_READY;
    }
    if ((handle != &s_fb) || !s_fb.is_open) {
        return IM_ERR_INVALID_PARAM;
    }

    return IM_OK;
}

error_code_t fb_register_device(fb_device_t *dev)
{
    error_code_t ret = IM_OK;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->name != NULL);
    IM_PARAM_CHECK(dev->ops != NULL);
    IM_PARAM_CHECK(dev->ops->open != NULL);
    IM_PARAM_CHECK(dev->ops->close != NULL);
    IM_PARAM_CHECK(dev->ops->enable != NULL);
    IM_PARAM_CHECK(dev->ops->disable != NULL);
    IM_PARAM_CHECK(dev->ops->is_enabled != NULL);
    IM_PARAM_CHECK(dev->ops->get_info != NULL);
    IM_PARAM_CHECK(dev->ops->set_config != NULL);
    IM_PARAM_CHECK(dev->ops->enable_config != NULL);
    IM_PARAM_CHECK(dev->ops->disable_config != NULL);
    IM_PARAM_CHECK((dev->ops->pan_display != NULL) ||
                   (dev->ops->pan_display_ex != NULL));

    os_mutex_lock(&s_fb_lock);
    if (s_fb.device != NULL) {
        ret = IM_ERR_ALREADY_REGISTERED;
        goto out_unlock;
    }

    s_fb.device = dev;

out_unlock:
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_open(const char *name, fb_handle_t **handle_out)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle_out != NULL);

    *handle_out = NULL;
    IM_PARAM_CHECK(name != NULL);

    os_mutex_lock(&s_fb_lock);
    if (s_fb.device == NULL) {
        ret = IM_ERR_NOT_READY;
        goto out_unlock;
    }
    if (strcmp(s_fb.device->name, name) != 0) {
        ret = IM_ERR_NOT_FOUND;
        goto out_unlock;
    }
    if (s_fb.is_open) {
        ret = IM_ERR_BUSY;
        goto out_unlock;
    }

    ret = s_fb.device->ops->open(s_fb.device);
    if (ret == IM_OK) {
        s_fb.is_open = true;
        *handle_out = &s_fb;
    }

out_unlock:
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_close(fb_handle_t *handle)
{
    error_code_t ret = IM_OK;

    bool enabled;

    IM_PARAM_CHECK(handle != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret != IM_OK) {
        goto out_unlock;
    }

    ret = s_fb.device->ops->is_enabled(s_fb.device, &enabled);
    if (ret == IM_OK && enabled) {
        ret = IM_ERR_BUSY;
    }
    if (ret == IM_OK) {
        ret = s_fb.device->ops->close(s_fb.device);
        if (ret == IM_OK) {
            s_fb.is_open = false;
        }
    }

out_unlock:
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_enable(fb_handle_t *handle)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret == IM_OK) {
        ret = s_fb.device->ops->enable(s_fb.device);
    }
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_disable(fb_handle_t *handle)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret == IM_OK) {
        ret = s_fb.device->ops->disable(s_fb.device);
    }
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_is_enabled(fb_handle_t *handle, bool *enabled)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);
    IM_PARAM_CHECK(enabled != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret == IM_OK) {
        ret = s_fb.device->ops->is_enabled(s_fb.device, enabled);
    }
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_get_info(fb_handle_t *handle, fb_info_t *info)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);
    IM_PARAM_CHECK(info != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret == IM_OK) {
        ret = s_fb.device->ops->get_info(s_fb.device, info);
    }
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_set_config(fb_handle_t *handle, const fb_layer_config_t *config)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);
    IM_PARAM_CHECK(config != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret == IM_OK) {
        ret = s_fb.device->ops->set_config(s_fb.device, config);
    }
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_enable_config(fb_handle_t *handle)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret == IM_OK) {
        ret = s_fb.device->ops->enable_config(s_fb.device);
    }
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_disable_config(fb_handle_t *handle)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret == IM_OK) {
        ret = s_fb.device->ops->disable_config(s_fb.device);
    }
    os_mutex_unlock(&s_fb_lock);

    return ret;
}

error_code_t fb_pan_display(fb_handle_t *handle, uint32_t frame_index)
{
    return fb_pan_display_ex(handle, frame_index, FB_PAN_FLAG_NONE);
}

error_code_t fb_pan_display_ex(fb_handle_t *handle, uint32_t frame_index,
                               uint32_t flags)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);
    if ((flags & ~FB_PAN_FLAG_ALL) != 0U) {
        return IM_ERR_INVALID_PARAM;
    }

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    os_mutex_unlock(&s_fb_lock);
    if (ret != IM_OK) {
        return ret;
    }

    if ((flags == FB_PAN_FLAG_NONE) &&
        (s_fb.device->ops->pan_display != NULL)) {
        return s_fb.device->ops->pan_display(s_fb.device, frame_index);
    }
    if (s_fb.device->ops->pan_display_ex == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_fb.device->ops->pan_display_ex(s_fb.device, frame_index, flags);
}

error_code_t fb_get_input_source(fb_handle_t *handle, fb_layer_source_t *source)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);
    IM_PARAM_CHECK(source != NULL);
    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    if (ret != IM_OK) {
        os_mutex_unlock(&s_fb_lock);
        return ret;
    }
    os_mutex_unlock(&s_fb_lock);
    IM_PARAM_CHECK_RETURN(s_fb.device->ops->get_input_source != NULL,
                          IM_ERR_UNSUPPORTED);
    return s_fb.device->ops->get_input_source(s_fb.device, source);
}

error_code_t fb_get_frame_end_count(fb_handle_t *handle, uint64_t *count)
{
    error_code_t ret;

    IM_PARAM_CHECK(handle != NULL);
    IM_PARAM_CHECK(count != NULL);

    os_mutex_lock(&s_fb_lock);
    ret = fb_validate_open_handle(handle);
    os_mutex_unlock(&s_fb_lock);
    if (ret != IM_OK) {
        return ret;
    }
    IM_PARAM_CHECK_RETURN(s_fb.device->ops->get_frame_end_count != NULL,
                          IM_ERR_UNSUPPORTED);
    return s_fb.device->ops->get_frame_end_count(s_fb.device, count);
}
