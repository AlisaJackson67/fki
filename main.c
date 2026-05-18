#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lodepng.h"

// у меня такая идея: сначала немного размыть картинку с помощью гауссова размытия, затем отобрать
// те точки, у которых яркость больше адаптивого порога (вычисляется отдельно для каждого пикселя).
// затем убрать точки, яркость которых больше фиксированного порога. после этого убрать те точки,
// вокруг которых дисперсия больше некоторого порога (убираем точки на суше). затем находим
// связные области из пикселей, которые остались, считаем их площадья, и если они подходят по размеру,
// то считаем их за танкеры.

// в общем, я попыталась написать универсальную программу для чб фотографий. получилось не идеально -
// куски суши и текста все равно попадают, не все танкеры около суши считаются, некоторые
// сливаются в пятно, но удалённые от берега танкеры находятся хорошо

// извините ещё раз, пожалуйста, что так затянула с работой. она заняла немного больше времени,
// чем я думала. надеюсь, что вы проверите её

//переводим картинку в массив
unsigned char* load_png(const char* filename, unsigned int* width, unsigned int* height) {
    unsigned char* image = NULL;
    int error = lodepng_decode32_file(&image, width, height, filename);
    if (error != 0) {
        printf("error %u: %s\n", error, lodepng_error_text(error));
    }
    return image;
}

// цветной в чб (яркость)
void color_to_bw(const unsigned char* image, unsigned char* gray, int w, int h) {
    for (int i = 0; i < w * h; i++) {
        int idx = i * 4;
        unsigned char r = image[idx];
        unsigned char g = image[idx + 1];
        unsigned char b = image[idx + 2];
        gray[i] = (unsigned char)(0.299 * r + 0.587 * g + 0.114 * b);
    }
}

// для визуализации
void write_png(const char* filename, const unsigned char* image, unsigned width, unsigned height) {
    unsigned char* png;
    long unsigned int pngsize;
    int error = lodepng_encode32(&png, &pngsize, image, width, height);
    if (error == 0) {
        lodepng_save_file(png, pngsize, filename);
    } else {
        printf("error %u: %s\n", error, lodepng_error_text(error));
    }
    free(png);
}

// гауссово размытие
void Gauss_blur(unsigned char *col, unsigned char *blr_pic, int width, int height) {
    int i, j;
    for (i = 1; i < height - 1; i++) {
        for (j = 1; j < width - 1; j++) {
            blr_pic[width * i + j] = (unsigned char)(
                0.4 * col[width * i + j] +
                0.1 * (col[width * (i + 1) + j] + col[width * (i - 1) + j] +
                       col[width * i + (j + 1)] + col[width * i + (j - 1)]) +
                0.05 * (col[width * (i + 1) + (j + 1)] + col[width * (i + 1) + (j - 1)] +
                        col[width * (i - 1) + (j + 1)] + col[width * (i - 1) + (j - 1)]));
        }
    }
    for (i = 0; i < height; i++) {
        for (j = 0; j < width; j++) {
            if (i == 0 || i == height - 1 || j == 0 || j == width - 1)
                blr_pic[width * i + j] = col[width * i + j];
        }
    }
}

// вычисляет сумму яркостей пикселей в прямоугольнике от левого верхнего края фотографии
// до текущего пикселя. эта функция используется для быстрого вычисления суммы яркостей
// пикселей в произвольном прямоугольнике (за 4 операции для каждого пикселя).
// из этих сумм выстраивается изображение. это нужно для адаптивного порога и дисперсии
void build_integral_image(const unsigned char* gray, unsigned int* integral, int w, int h) {
    for (int y = 0; y < h; y++) {
        unsigned int row_sum = 0;
        for (int x = 0; x < w; x++) {
            row_sum += gray[y * w + x];
            integral[y * w + x] = row_sum;
            if (y > 0) integral[y * w + x] += integral[(y - 1) * w + x];
        }
    }
}

// аналогично строится изображение для квадратов яркости (для дисперсии)
void build_integral_sq(const unsigned char* gray, unsigned int* integral, unsigned long long* integral_sq, int w, int h) {
    for (int y = 0; y < h; y++) {
        unsigned int row_sum = 0;
        unsigned long long row_sum_sq = 0;
        for (int x = 0; x < w; x++) {
            unsigned char val = gray[y * w + x];
            row_sum += val;
            row_sum_sq += (unsigned long long)val * val;
            integral[y * w + x] = row_sum;
            integral_sq[y * w + x] = row_sum_sq;
            if (y > 0) {
                integral[y * w + x] += integral[(y - 1) * w + x];
                integral_sq[y * w + x] += integral_sq[(y - 1) * w + x];
            }
        }
    }
}

//вычисляет сумму яркостей в произвольном прямоугольнике
unsigned int integral_sum(const unsigned int* integral, int w, int h, int x1, int y1, int x2, int y2) {
    if (x1 < 0) x1 = 0;
    if (x2 > w) x2 = w;
    if (y1 < 0) y1 = 0;
    if (y2 > h) y2 = h;
    unsigned int sum = integral[(y2 - 1) * w + (x2 - 1)];
    if (x1 > 0) sum -= integral[(y2 - 1) * w + (x1 - 1)];
    if (y1 > 0) sum -= integral[(y1 - 1) * w + (x2 - 1)];
    if (x1 > 0 && y1 > 0) sum += integral[(y1 - 1) * w + (x1 - 1)];
    return sum;
}

// маска яркости (исключает всё, что ярче определенного порога)
void create_land_mask(const unsigned char* gray, unsigned char* mask, int w, int h, int window_size, unsigned char bright_threshold) {
    unsigned int* integral = (unsigned int*)malloc(w * h * sizeof(unsigned int));
    build_integral_image(gray, integral, w, h);
    int half = window_size / 2;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int x1 = x - half, x2 = x + half + 1;
            int y1 = y - half, y2 = y + half + 1;
            if (x1 < 0) x1 = 0; if (x2 > w) x2 = w;
            if (y1 < 0) y1 = 0; if (y2 > h) y2 = h;
            unsigned int sum = integral_sum(integral, w, h, x1, y1, x2, y2);
            int count = (x2 - x1) * (y2 - y1);
            unsigned char mean = (unsigned char)(sum / count);
            mask[y * w + x] = (mean < bright_threshold) ? 255 : 0;
        }
    }
    free(integral);
}

// зеркальное отражение фотографии по всем направлениям для корректной обработки краев
// (для адаптивного порога и дисперсии)
unsigned char* pad_image(const unsigned char* gray, int w, int h, int half) {
    int new_w = w + 2 * half;
    int new_h = h + 2 * half;
    unsigned char* padded = (unsigned char*)malloc(new_w * new_h);
    for (int y = 0; y < new_h; y++) {
        for (int x = 0; x < new_w; x++) {
            int src_x = x - half;
            int src_y = y - half;
            if (src_x < 0) src_x = -src_x;
            if (src_x >= w) src_x = 2 * w - 2 - src_x;
            if (src_y < 0) src_y = -src_y;
            if (src_y >= h) src_y = 2 * h - 2 - src_y;
            padded[y * new_w + x] = gray[src_y * w + src_x];
        }
    }
    return padded;
}

// адаптивный порог яркости. считает среднее значение яркости вокруг пикселя и сравнивает со
// значением яркости самого пикселя. если разность больше дельта - это потенциальный танкер.
// среднее значение яркости вычисляется в двух прямоугольниках над пикселем и под ним. я это
// сделала из-за того, что много танкеров находятся около надписи, а она очень яркая,
// поэтому пришлось раздвинуть область
void adaptive_threshold(const unsigned char* gray, unsigned char* binary, int w, int h, int window_size, int gap, int delta) {
    int half = window_size / 2;
    int strip_half = window_size / 8;
    int pad = half + gap + strip_half;
    unsigned char* padded = pad_image(gray, w, h, pad);
    int pad_w = w + 2 * pad;
    int pad_h = h + 2 * pad;
    unsigned int* integral = (unsigned int*)malloc(pad_w * pad_h * sizeof(unsigned int));
    build_integral_image(padded, integral, pad_w, pad_h);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int px = x + pad;
            int py = y + pad;
            int y1_top = py - half - gap - strip_half;
            int y2_top = py - half - gap + strip_half;
            int y1_bot = py + half + gap - strip_half;
            int y2_bot = py + half + gap + strip_half;
            int x1 = px - half;
            int x2 = px + half + 1;
            unsigned int sum_top = integral_sum(integral, pad_w, pad_h, x1, y1_top, x2, y2_top);
            int count_top = (x2 - x1) * (y2_top - y1_top);
            unsigned int sum_bot = integral_sum(integral, pad_w, pad_h, x1, y1_bot, x2, y2_bot);
            int count_bot = (x2 - x1) * (y2_bot - y1_bot);
            int total_count = count_top + count_bot;
            if (total_count == 0) {
                binary[y * w + x] = 0;
                continue;
            }
            unsigned int total_sum = sum_top + sum_bot;
            unsigned char mean = (unsigned char)(total_sum / total_count);
            if (gray[y * w + x] > mean + delta)
                binary[y * w + x] = 255;
            else
                binary[y * w + x] = 0;
        }
    }

    free(integral);
    free(padded);
}

// вычисляем дисперсию вокруг наших потенциальных наших танкеров. картинка воды гладкая,
// а картинка суши неровная, там яркость резко скачет. значит, у воды низкая дисперсия, а
// у суши - высокая. будем вычислять дисперсию в прямоугольнике над пикселем (опять же из-за
// надписей на картинке), если она больше определенного порога - это не танкер
void create_water_mask_strips(const unsigned char* gray, unsigned char* mask, int w, int h, int window_size, int gap, int x_offset, float var_threshold) {
    int half = window_size / 2;
    int strip_half = window_size / 8;
    int pad = half + gap + strip_half + (x_offset > 0 ? x_offset : -x_offset);
    unsigned char* padded = pad_image(gray, w, h, pad);
    int pad_w = w + 2 * pad;
    int pad_h = h + 2 * pad;
    unsigned int* integral = (unsigned int*)malloc(pad_w * pad_h * sizeof(unsigned int));
    unsigned long long* integral_sq = (unsigned long long*)malloc(pad_w * pad_h * sizeof(unsigned long long));
    build_integral_sq(padded, integral, integral_sq, pad_w, pad_h);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int px = x + pad;
            int py = y + pad;
            int y1 = py - half - gap - strip_half;
            int y2 = py - half - gap + strip_half;
            int x1 = px - half + x_offset;
            int x2 = px + half + 1 + x_offset;
            unsigned int sum = integral_sum(integral, pad_w, pad_h, x1, y1, x2, y2);
            int count = (x2 - x1) * (y2 - y1);
            unsigned long long sum_sq = integral_sq[(y2 - 1) * pad_w + (x2 - 1)];
            if (x1 > 0) sum_sq -= integral_sq[(y2 - 1) * pad_w + (x1 - 1)];
            if (y1 > 0) sum_sq -= integral_sq[(y1 - 1) * pad_w + (x2 - 1)];
            if (x1 > 0 && y1 > 0) sum_sq += integral_sq[(y1 - 1) * pad_w + (x1 - 1)];
            if (count <= 0) {
                mask[y * w + x] = 0;
                continue;
            }
            float mean = (float)sum / count;
            float mean_sq = (float)((double)sum_sq / count);
            float var = mean_sq - mean * mean;
            mask[y * w + x] = (var < var_threshold) ? 255 : 0;
        }
    }
    free(integral);
    free(integral_sq);
    free(padded);
}

// с помощью заливки вычисляем площадь каждой связной области, которая осталась. это будущие танкеры
int flood_fill_and_area(unsigned char* img, int x, int y, int w, int h, int max_area) {
    if (x < 0 || x >= w || y < 0 || y >= h) return 0;
    if (img[y * w + x] != 255) return 0;
    int* stack_x = (int*)malloc(w * h * sizeof(int));
    int* stack_y = (int*)malloc(w * h * sizeof(int));
    if (!stack_x || !stack_y) {
        free(stack_x); free(stack_y);
        return 0;
    }
    int top = 0;
    stack_x[top] = x;
    stack_y[top] = y;
    top++;
    img[y * w + x] = 128;
    int area = 1;
    int dirs[4][2] = {{1,0},{-1,0},{0,1},{0,-1}};
    while (top > 0) {
        top--;
        int cx = stack_x[top];
        int cy = stack_y[top];
        for (int d = 0; d < 4; d++) {
            int nx = cx + dirs[d][0];
            int ny = cy + dirs[d][1];
            if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
            if (img[ny * w + nx] != 255) continue;
            img[ny * w + nx] = 128;
            area++;
            if (area > max_area) {
                free(stack_x);
                free(stack_y);
                return area;
            }
            stack_x[top] = nx;
            stack_y[top] = ny;
            top++;
        }
    }
    free(stack_x);
    free(stack_y);
    return area;
}

// берем только те связные области, размер которых варьируется от min_area до max_area пикселей,
// и считаем их
int count_objects_filtered(unsigned char* binary, int w, int h, int min_area, int max_area) {
    int count = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (binary[y * w + x] == 255) {
                int area = flood_fill_and_area(binary, x, y, w, h, max_area);
                if (area >= min_area && area <= max_area) count++;
            }
        }
    }
    return count;
}


int main() {
    const char* filename = "tankers_bw.png";
    unsigned int width, height;

    unsigned char* image = load_png(filename, &width, &height);
    if (!image) {
        printf("Problem reading picture from the file %s.\n", filename);
        return -1;
    }

    // переводим в чб
    unsigned char* gray = (unsigned char*)malloc(width * height);
    color_to_bw(image, gray, width, height);

    // гауссово размытие
    unsigned char* blurred = (unsigned char*)malloc(width * height);
    Gauss_blur(gray, blurred, width, height);

    // адаптивный порог
    unsigned char* binary = (unsigned char*)malloc(width * height);
    adaptive_threshold(blurred, binary, width, height, 25, 28, 16);

    // фиксированный порог яркости
    unsigned char* bright_mask = (unsigned char*)malloc(width * height);
    create_land_mask(blurred, bright_mask, width, height, 21, 60);
    for (int i = 0; i < width * height; i++)
        binary[i] &= bright_mask[i];
    free(bright_mask);

    // маска по дисперсии
    unsigned char* water_mask = (unsigned char*)malloc(width * height);
    create_water_mask_strips(blurred, water_mask, width, height, 20, 20, 20, 400.0f);
    for (int i = 0; i < width * height; i++)
        binary[i] &= water_mask[i];
    free(water_mask);

    // считаем танкеры
    int tankers = count_objects_filtered(binary, width, height, 3, 20);
    printf("number of tankers: %d\n", tankers);

    // визуализация
    unsigned char* visual = (unsigned char*)malloc(width * height * 4);
    for (int i = 0; i < width * height; i++) {
        visual[i * 4 + 0] = image[i * 4 + 0];
        visual[i * 4 + 1] = image[i * 4 + 1];
        visual[i * 4 + 2] = image[i * 4 + 2];
        visual[i * 4 + 3] = image[i * 4 + 3];
    }
    for (int i = 0; i < width * height; i++) {
        if (binary[i] == 128) {
            visual[i * 4 + 0] = 255;
            visual[i * 4 + 1] = 0;
            visual[i * 4 + 2] = 0;
            visual[i * 4 + 3] = 255;
        }
    }
    write_png("detected.png", visual, width, height);
    free(visual);

    // освобождение памяти
    free(blurred);
    free(binary);
    free(image);

    return 0;
}